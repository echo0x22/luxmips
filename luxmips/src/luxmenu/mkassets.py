#!/usr/bin/env python3
"""Assets for LuxMenu, rendered on the laptop from the approved design generator.

The design generator (luxmips/tools/design/luxmenu_mock.py) is the source of truth for fonts,
sizes, weights, colours, icons and the soft (video plane) pictures. This script imports it and
packs what the projector needs into luxmenu.dat, so the device never runs a font engine or a
blur: it only blits coverage masks, decodes stills and draws lines and rings in integers.

  python3 mkassets.py [OUT]          default ./luxmenu.dat (~1 min, needs Pillow+raqm, numpy, scipy, lz4)

File format (little endian): "LMD2", u32 block count, then an index of 44 bytes per block
  u32 kind (fourcc), char name[24], u32 offset in the file, u32 raw size, u32 stored size,
  u32 flags (1 = LZ4 block),
  then the payloads (the menu maps the file and unpacks a block when it is first used). Kinds:
  FONT  u16 size, ascent, descent, nglyph, nkern, flags; glyphs {u32 cp; i32 adv64; i16 bx, by;
        u16 w, h; i32 inkl64, inkr64; u32 off}; kerns {u32 left<<16|right; i32 k64}; bitmaps.
        Tabular forms (feature tnum) are stored at U+E030..E03E: digits, then : . , - and space.
  MASK  u16 w, h; i16 ox, oy (top-left relative to the anchor); w*h coverage
  ARGB  u16 w, h; i16 ox, oy; i16 adv, 0; w*h u32 premultiplied 0xAARRGGBB
  STIL  u16 w, h (640x360); Y as 10-bit MED-predicted residuals, then Cb, Cr (8 bit) the same way;
        residual zigzag bytes, 255 = escape + u16. The device dithers Y to 8 bit (position hash).
  PTCH  u16 w, h; i16 cx, cy (centre, plane px); i8 dY[w*h], dCb[w/2*h/2], dCr[...]: additive
"""
import os, sys, struct, math
import numpy as np
from PIL import Image, ImageDraw
import lz4.block

HERE = os.path.dirname(os.path.abspath(__file__))
GEN = os.path.normpath(os.path.join(HERE, "../../tools/design"))
sys.path.insert(0, GEN)
import luxmenu_mock as M                                     # noqa: E402

SS = M.SS
W, H = M.W, M.H

# ---------------------------------------------------------------- packing
blocks = []

def add(kind, name, payload, compress=True):
    raw = bytes(payload)
    stored, flags = raw, 0
    if compress and len(raw) > 64:
        c = lz4.block.compress(raw, mode="high_compression", compression=12, store_size=False)
        if len(c) < len(raw):
            stored, flags = c, 1
    nm = name.encode()[:23].ljust(24, b"\0")
    blocks.append((kind.encode() + nm, len(raw), flags, stored))
    return len(stored)

# ---------------------------------------------------------------- fonts
ASCII = [c for c in range(0x20, 0x7f)]
LATIN1 = [c for c in range(0xa0, 0x100)]
CYR = [c for c in range(0x400, 0x460)]
EXTRA = [0x2013, 0x2014, 0x2018, 0x2019, 0x201c, 0x201d, 0x2026, 0x2039, 0x203a, 0x2116, 0x2190, 0x2192,
         0x2212, 0x2022]
FULL = ASCII + LATIN1 + CYR + EXTRA
CLOCK = [ord(c) for c in "0123456789: -"]
KERNSET = [c for c in range(0x21, 0x7f)] + [c for c in range(0x410, 0x450)] + [0x401, 0x451, 0x20]
TNUM = 0xE030
TNUM_CHARS = "0123456789:.,- "                 # Inter's tnum also changes these five

# (asset name, face, size, weight, charset, tnum digits, kerning)
FONTS = [("i18sb", "inter", 18, 620, FULL, True, False),       # micro caps: tracked, no kerning
         ("i22", "inter", 22, 420, FULL, True, True),
         ("i22sb", "inter", 22, 620, FULL, True, True),
         ("i24", "inter", 24, 420, FULL, True, True),
         ("i24sb", "inter", 24, 620, FULL, True, True),
         ("i28", "inter", 28, 420, FULL, True, True),
         ("i28sb", "inter", 28, 620, FULL, True, True),
         ("i36", "inter", 36, 420, FULL, True, True),
         ("i36sb", "inter", 36, 620, FULL, True, True),
         ("i52sb", "inter", 52, 620, FULL, True, True),
         ("i64sb", "inter", 64, 620, FULL, False, True),    # (unused by default; kept small: ASCII only)
         ("c92", "inter", 92, 220, CLOCK, True, False),
         ("c196", "inter", 196, 180, CLOCK, True, False),
         ("m22", "mono", 22, 0, FULL, False, False),
         ("m24", "mono", 24, 0, FULL, False, False)]
FONTS = [f for f in FONTS if f[0] != "i64sb"]

def glyph_bitmap(f3, s, feat):
    """Render one glyph at SS x and box-reduce, with the pen origin on the 1x pixel grid
    (exactly what the generator does for whole strings: draw at SS, img.reduce(SS))."""
    l, t, r, b = f3.getbbox(s, anchor="ls", features=feat)
    if r <= l or b <= t:
        return None
    L, T = (l // SS) * SS - SS, (t // SS) * SS - SS
    R, B = -(-r // SS) * SS + SS, -(-b // SS) * SS + SS
    img = Image.new("L", (R - L, B - T), 0)
    ImageDraw.Draw(img).text((-L, -T), s, font=f3, fill=255, anchor="ls", features=feat)
    hi = np.asarray(img)
    ink = np.nonzero((hi > 40).any(axis=0))[0]
    inkl = (ink[0] + L) / SS if len(ink) else 0.0
    inkr = (ink[-1] + 1 + L) / SS if len(ink) else 0.0
    a = np.asarray(img.reduce(SS))
    ys, xs = np.nonzero(a)
    if not len(xs):
        return None
    y0, y1, x0, x1 = ys.min(), ys.max() + 1, xs.min(), xs.max() + 1
    return a[y0:y1, x0:x1].copy(), L // SS + x0, T // SS + y0, inkl, inkr

def glyph_in_context(f3, before, s, after, feat):
    """A glyph as it is shaped between neighbours (Inter raises a colon between figures, a
    contextual alternate): render before+s+after and keep only the middle glyph's advance."""
    a0 = f3.getlength(before, features=feat); a1 = a0 + f3.getlength(s, features=feat)
    l, t, r, b = f3.getbbox(before + s + after, anchor="ls", features=feat)
    L, T = (l // SS) * SS - SS, (t // SS) * SS - SS
    R, B = -(-r // SS) * SS + SS, -(-b // SS) * SS + SS
    img = Image.new("L", (R - L, B - T), 0)
    ImageDraw.Draw(img).text((-L, -T), before + s + after, font=f3, fill=255, anchor="ls", features=feat)
    hi = np.asarray(img).copy()
    c0, c1 = int(round(a0)) - L, int(round(a1)) - L
    hi[:, :max(0, c0)] = 0; hi[:, max(0, c1):] = 0
    hi[:, :max(0, (c0 // SS) * SS)] = 0
    shift = (int(round(a0)) // SS) * SS               # keep the 1x grid on the glyph's own pen position
    img = Image.fromarray(hi)
    ink = np.nonzero((hi > 40).any(axis=0))[0]
    inkl = (ink[0] + L - shift) / SS if len(ink) else 0.0
    inkr = (ink[-1] + 1 + L - shift) / SS if len(ink) else 0.0
    small = np.asarray(img.reduce(SS))
    ys, xs = np.nonzero(small)
    y0, y1, x0, x1 = ys.min(), ys.max() + 1, xs.min(), xs.max() + 1
    return small[y0:y1, x0:x1].copy(), (L - shift) // SS + x0, T // SS + y0, inkl, inkr

def build_font(name, face, size, wt, charset, tnum, kern):
    f3 = M.font(face, size, wt)
    asc, desc = [v / SS for v in f3.getmetrics()]
    entries, bitmaps, off = [], [], 0
    cps = [(cp, chr(cp), None) for cp in charset]
    if tnum:
        cps += [(TNUM + i, c, ["tnum"]) for i, c in enumerate(TNUM_CHARS) if ord(c) in charset]
    for cp, s, feat in cps:
        adv = f3.getlength(s, features=feat) / SS
        g = glyph_in_context(f3, "0", s, "0", feat) if feat and s == ":" else glyph_bitmap(f3, s, feat)
        if g is None:
            entries.append((cp, adv, 0, 0, 0, 0, 0.0, 0.0, 0))
            continue
        a, bx, by, inkl, inkr = g
        entries.append((cp, adv, bx, by, a.shape[1], a.shape[0], inkl, inkr, off))
        bitmaps.append(a.tobytes()); off += a.size
    kerns = []
    if kern:
        have = set(charset)
        ks = [c for c in KERNSET if c in have]
        single = {c: f3.getlength(chr(c)) for c in ks}
        for a_ in ks:
            for b_ in ks:
                kk = f3.getlength(chr(a_) + chr(b_)) - single[a_] - single[b_]
                k64 = int(round(kk / SS * 64))
                if k64:
                    kerns.append((a_ << 16 | b_, k64))
    kerns.sort()
    entries.sort()
    out = bytearray(struct.pack("<HHHHHH", size, int(round(asc)), int(round(desc)), len(entries), len(kerns), 0))
    for cp, adv, bx, by, w, h, inkl, inkr, o in entries:
        out += struct.pack("<IihhHHiiI", cp, int(round(adv * 64)), bx, by, w, h,
                           int(round(inkl * 64)), int(round(inkr * 64)), o)
    for p, k64 in kerns:
        out += struct.pack("<Ii", p, k64)
    out += b"".join(bitmaps)
    n = add("FONT", name, out)
    print("  font %-6s %3d glyphs %5d kerns  %7d bytes raw  %7d stored" % (name, len(entries), len(kerns), len(out), n))

# ---------------------------------------------------------------- masks and sprites from the generator's own drawing code
def capture(draw, box=None):
    """Run a generator drawing call on an empty UI and return (premultiplied rgb, alpha) arrays."""
    ui = M.UI()
    draw(ui)
    ui.flush()
    return ui.rgb, ui.a

def crop_alpha(a, cx, cy):
    ys, xs = np.nonzero(a > 1 / 512)
    y0, y1, x0, x1 = ys.min(), ys.max() + 1, xs.min(), xs.max() + 1
    return a[y0:y1, x0:x1], x0 - cx, y0 - cy

def add_mask(name, a, cx, cy):
    m, ox, oy = crop_alpha(a, cx, cy)
    q = np.clip(np.round(m * 255), 0, 255).astype(np.uint8)
    add("MASK", name, struct.pack("<HHhh", q.shape[1], q.shape[0], ox, oy) + q.tobytes())

def add_argb(name, rgb, a, cx, cy, adv=0):
    ys, xs = np.nonzero(a > 1 / 512)
    y0, y1, x0, x1 = ys.min(), ys.max() + 1, xs.min(), xs.max() + 1
    A = np.clip(np.round(a[y0:y1, x0:x1] * 255), 0, 255).astype(np.uint32)
    C = np.clip(np.round(rgb[y0:y1, x0:x1] * 255), 0, 255).astype(np.uint32)
    C = np.minimum(C, A[..., None])
    px = (A << 24) | (C[..., 0] << 16) | (C[..., 1] << 8) | C[..., 2]
    add("ARGB", name, struct.pack("<HHhhhh", x1 - x0, y1 - y0, x0 - cx, y0 - cy, int(round(adv)), 0) +
        px.astype("<u4").tobytes())

# icon variants used by the screens: (name, scale, stroke width)
ICONS = []
for n in ("cast", "hdmi", "media", "apps", "settings"):
    ICONS += [(n, 12, 2.0), (n, 15, 2.4)]                              # Home: resting, lit
ICONS += [("wifi", 9.5, 2.0), ("phone", 20, 2.0), ("laptop", 24, 2.0), ("cast", 13, 2.2), ("chev", 7, 1.8),
          ("hdmi", 6.5, 1.6), ("phone", 7.5, 1.6), ("chev", 7, 2.0), ("chev-d", 7, 2.0), ("chev", 9, 2.0),
          ("chev", 8, 2.2), ("chev-l", 8, 2.2), ("chev", 8, 2.0), ("chev-l", 8, 2.0), ("lock", 10, 2.0),
          ("lock", 8, 1.8), ("sound", 12, 2.0), ("usb", 11, 2.0), ("folders", 24, 2.0)]
for n in ("wifi", "picture", "sound", "system", "about", "power", "videos", "music", "photos", "folders",
          "games", "flame", "timer", "prism", "apps"):
    ICONS += [(n, 11, 2.0), (n, 11, 2.2)]                              # Settings, Media and Games categories
for n in ("pattern", "ambient", "terminal", "monitor", "flame", "games", "prism", "wifi", "logs", "lamp", "timer",
          "slides", "speed", "stick", "backup", "remote", "drop", "radio", "sketch", "key", "laptop", "media",
          "apps", "settings", "cast", "hdmi", "picture", "sound", "system", "about", "power", "music", "photos",
          "videos", "folders", "usb"):
    ICONS += [(n, 10, 1.9), (n, 11.5, 2.3)]                            # Apps: element, focused element
ICONS = list(dict.fromkeys(ICONS))

def icon_key(n, s, w): return "%s@%g/%g" % (n, s, w)

def build_icons():
    for n, s, w in ICONS:
        cx, cy = 96, 96
        _, a = capture(lambda ui: M.icon(ui, n, cx, cy, s, (255, 255, 255), 1.0, w))
        add_mask(icon_key(n, s, w), a, cx, cy)
    print("  %d icon masks" % len(ICONS))

def build_sprites():
    # key legends: the generator's keycap(); anchor = (x, baseline)
    for key in ("OK", "BACK", "MENU", "INPUT", "PLAY", "VOL", "UD", "LR", "DPAD", "BACKHOLD"):
        x, y = 100, 100
        holder = {}
        def draw(ui):
            holder["w"] = M.keycap(ui, x, y, key)
        rgb, a = capture(draw)
        add_argb("key-" + key, rgb, a, x, y, holder["w"] * 64)     # advance in 1/64 px
    # wordmarks: Home/Cast/HDMI (30 px) and About (64 px), anchor = (x, baseline)
    rgb, a = capture(lambda ui: M.wordmark(ui, 100, 100, 30))
    add_argb("wordmark30", rgb, a, 100, 100)
    def about_mark(ui):
        w = M.T(ui, 100, 100, "lux", 64, 760, (255, 236, 208)); M.T(ui, 100 + w + 6, 100, "mips", 64, 250, (160, 158, 160))
    rgb, a = capture(about_mark)
    add_argb("wordmark64", rgb, a, 100, 100)
    # dashed rings: an app that cannot start yet (Needs= missing), and the small legend mark
    _, a = capture(lambda ui: M.dashed_ring(ui, 100, 100, 25, (255, 255, 255), 1.5, 1, 14))
    add_mask("dashring25", a, 100, 100)
    _, a = capture(lambda ui: M.dashed_ring(ui, 100, 100, 7, (255, 255, 255), 1.5, 1, 8))
    add_mask("dashring7", a, 100, 100)
    # dynamic exit glint on the Home lens rim (follows the live ray angle at 60 Hz)
    yy, xx = np.mgrid[-28:29, -28:29].astype(np.float32)
    r2 = xx * xx + yy * yy
    add_mask("glint", np.exp(-r2 / (2.0 * 9.5 * 9.5)), 28, 28)
    add_mask("glintcore", np.exp(-r2 / (2.0 * 3.4 * 3.4)), 28, 28)
    print("  key legends, wordmarks, dashed rings, dynamic lens glint")

# ---------------------------------------------------------------- soft layer: plane stills and patches
def plane_yuv(acc):
    """The generator's plane_store() without the Y dither: Y kept at 10 bit (x4) so the device can
    dither it itself (same 640x360 4:2:0 video-range layout)."""
    a = M._resize(np.clip(acc, 0, 1).astype(np.float32), (W // 2, H // 2), Image.LANCZOS)
    r, g, b = a[:, :, 0], a[:, :, 1], a[:, :, 2]
    y = 16 + 219 * (0.299 * r + 0.587 * g + 0.114 * b)
    cb = 128 + 224 * (-0.168736 * r - 0.331264 * g + 0.5 * b)
    cr = 128 + 224 * (0.5 * r - 0.418688 * g - 0.081312 * b)
    y10 = np.clip(np.round(y * 4), 64, 940).astype(np.int32)
    sub = lambda c: np.clip(np.round(c.reshape(H // 4, 2, W // 4, 2).mean(axis=(1, 3))), 16, 240).astype(np.int32)
    return y10, sub(cb), sub(cr)

def med_residual(p):
    """LOCO-I median edge predictor; first row predicts from the left, first column from above."""
    p = p.astype(np.int64)
    a = np.zeros_like(p); b = np.zeros_like(p); c = np.zeros_like(p)
    a[:, 1:] = p[:, :-1]; b[1:, :] = p[:-1, :]; c[1:, 1:] = p[:-1, :-1]
    mx, mn = np.maximum(a, b), np.minimum(a, b)
    pred = np.where(c >= mx, mn, np.where(c <= mn, mx, a + b - c))
    pred[0, 1:] = p[0, :-1]; pred[1:, 0] = p[:-1, 0]; pred[0, 0] = 0
    r = p - pred
    z = np.where(r >= 0, 2 * r, -2 * r - 1)
    out = bytearray()
    zl = z.ravel().tolist()
    for v in zl:
        if v < 255:
            out.append(v)
        else:
            out += b"\xff" + struct.pack("<H", v)
    return out

def add_still(name, acc):
    y10, cb, cr = plane_yuv(acc)
    payload = struct.pack("<HH", W // 2, H // 2) + med_residual(y10) + med_residual(cb) + med_residual(cr)
    n = add("STIL", name, payload)
    print("  still %-10s %7d bytes stored" % (name, n))
    return y10, cb, cr

def add_patch(name, acc, cx, cy):
    """An additive soft patch (e.g. the Apps halo), in plane pixels around (cx, cy) plane px."""
    a = M._resize(np.clip(acc, 0, 1).astype(np.float32), (W // 2, H // 2), Image.LANCZOS)
    r, g, b = a[:, :, 0], a[:, :, 1], a[:, :, 2]
    dy = 219 * (0.299 * r + 0.587 * g + 0.114 * b)
    dcb = 224 * (-0.168736 * r - 0.331264 * g + 0.5 * b)
    dcr = 224 * (0.5 * r - 0.418688 * g - 0.081312 * b)
    sub = lambda c: c.reshape(H // 4, 2, W // 4, 2).mean(axis=(1, 3))
    dcb, dcr = sub(dcb), sub(dcr)
    ys, xs = np.nonzero(dy > 0.6)
    y0, y1 = (ys.min() // 2) * 2, -(-(ys.max() + 1) // 2) * 2
    x0, x1 = (xs.min() // 2) * 2, -(-(xs.max() + 1) // 2) * 2
    q = lambda v: np.clip(np.round(v), -127, 127).astype(np.int8).tobytes()
    payload = struct.pack("<HHhh", x1 - x0, y1 - y0, cx - x0, cy - y0) + q(dy[y0:y1, x0:x1]) + \
        q(dcb[y0 // 2:y1 // 2, x0 // 2:x1 // 2]) + q(dcr[y0 // 2:y1 // 2, x0 // 2:x1 // 2])
    n = add("PTCH", name, payload)
    print("  patch %-10s %dx%d plane px, %d bytes stored" % (name, x1 - x0, y1 - y0, n))

def header_plane(accent):
    pl = M.Plane(); ui = M.UI()
    M.lens(pl, ui, 82, 74, 15, power=.9)
    pl.blob(1180, 700, 240, M.k(accent, .17), 170)
    return pl

def build_stills():
    for f in range(5):                                              # Home, one per focused destination
        pl, _ = M.home(float(f), chrome=False)
        add_still("home%d" % f, pl.acc)
    pl, _ = M.cast_wait(); add_still("cast", pl.acc)
    pl, _ = M.hdmi_wait(); add_still("hdmi", pl.acc)
    add_still("media", header_plane(M.C_MEDIA).acc)
    add_still("apps", header_plane(M.C_APPS).acc)
    add_still("settings", header_plane(M.C_SET).acc)
    pl = header_plane(M.C_SET); M.lens(pl, M.UI(), M.R_X + 46, 206, 40); add_still("about", pl.acc)
    pl, _ = M.ambient(.35); add_still("ambient", pl.acc)
    # the Apps halo around the focused element (generator: two blobs on the plane)
    pl = M.Plane(base=(0, 0, 0)); fx, fy = 640, 360
    pl.blob(fx, fy, 40, M.k(M.LUX, .5), 26, .55); pl.blob(fx, fy, 70, M.k(M.C_APPS, .4), 50, .35)
    add_patch("apphalo", pl.acc, fx // 2, fy // 2)

# ---------------------------------------------------------------- the boot intro
# The intro that luxanim played as 20 fps full frames (luxmips/distro/splash/gen_combined.py) is
# drawn by the menu at 60 Hz instead: its soft glows as two plane stills (lens alone, then with the
# spectrum), the wordmark and "VF320" as sprites; beam, rings and core are the menu's own lines.
INTRO_GEN = os.path.join(HERE, "..", "..", "distro", "splash")

def build_intro():
    sys.path.insert(0, INTRO_GEN)
    import gen_combined as G
    from PIL import ImageFilter
    L = G.build_layers()
    # the soft parts only (the sharp line, rings and core are drawn by the menu)
    b = G.layer(); ImageDraw.Draw(b).line([(0, G.CY * G.SS), ((G.CX - G.R) * G.SS, G.CY * G.SS)], fill=G.WHITE, width=2 * G.SS)
    r = G.layer(); d = ImageDraw.Draw(r)
    d.ellipse(G.box(G.CX, G.CY, G.R), outline=G.WARM, width=3 * G.SS)
    d.ellipse(G.box(G.CX, G.CY, G.R * .6), outline=G.k(G.WARM, .42), width=1 * G.SS)
    d.ellipse(G.box(G.CX, G.CY, 6), fill=(255, 244, 224))
    h = G.layer(); ImageDraw.Draw(h).ellipse(G.box(G.CX, G.CY, G.R * 1.5), fill=G.k(G.WARM, .30))
    lens = L["bg"] + 0.9 * G.arr(G.blur(b, 5)) + 0.9 * G.arr(G.blur(r, 9)) + G.arr(G.blur(h, 80))
    add_still("intro1", lens)
    add_still("intro", lens + L["fan"])
    # the wordmark: its wide glow on the plane (a still with it), only the sharp letters as a
    # sprite (the glowing sprite was 600x250 px: fading it in cost frames)
    probe = ImageDraw.Draw(G.layer()); f1, f2 = G.font(96, 760), G.font(96, 200)
    w1 = probe.textlength("lux", font=f1) / G.SS; w2 = probe.textlength("mips", font=f2) / G.SS
    x0 = G.CX - (w1 + w2 + 8) / 2
    gl = G.layer(); ImageDraw.Draw(gl).text((x0 * G.SS, G.TY * G.SS), "lux", font=f1, fill=G.WARM)
    add_still("introw", lens + L["fan"] + 0.45 * G.arr(G.blur(gl, 34)))
    t = G.layer(); dd = ImageDraw.Draw(t)
    dd.text((x0 * G.SS, G.TY * G.SS), "lux", font=f1, fill=(255, 236, 208))
    dd.text(((x0 + w1 + 8) * G.SS, G.TY * G.SS), "mips", font=f2, fill=G.GREY)
    word = G.arr(t); a = np.clip(word.max(axis=2), 0, 1)
    add_argb("introword", np.minimum(np.clip(word, 0, 1), a[..., None]), a, int(G.CX), int(G.TY))
    sub = L["sub"]; a = np.clip(sub.max(axis=2), 0, 1)
    add_argb("introsub", np.minimum(np.clip(sub, 0, 1), a[..., None]), a, int(G.CX), 606)
    print("  intro: stills intro1, intro; sprites introword, introsub (lens %d,%d r%d)" % (G.CX, G.CY, G.R))

# ---------------------------------------------------------------- the pointer and the About swarm
def build_cursor():
    """The arrow, tip at the anchor, in the style of a modern desktop cursor (like the
    Vimix theme): a kite with rounded corners, a dark fill inside a light rim, a soft shadow. Drawn
    here from four points, not taken from a cursor theme. Fill and edge are masks tinted by the
    menu (the pointer dark in a light rim, the About swarm's cursors in their colours); "cursorglow"
    is the pointer's shadow, its anchor set so it falls 1 px right and 2 px down."""
    from PIL import ImageFilter
    S, OFF, CW, CH = 4, 18, 62, 72
    # the fill's corners before rounding (tip, bottom left, bottom, right): ~36 px tall with the
    # rim, readable across a room
    core = [(0.8, 1.1), (1.0, 24.5), (13.5, 32.5), (16.5, 18.1)]

    def grown(rad):     # the kite grown by a disc of radius rad: round corners, an even rim
        im = Image.new("L", (CW * S, CH * S), 0)
        d = ImageDraw.Draw(im)
        P = [((x + OFF) * S, (y + OFF) * S) for x, y in core]
        d.polygon(P, fill=255)
        w = rad * S
        for i, a in enumerate(P):
            d.line([a, P[(i + 1) % len(P)]], fill=255, width=int(round(2 * w)))
            d.ellipse([a[0] - w, a[1] - w, a[0] + w, a[1] + w], fill=255)
        return im
    down = lambda im: np.asarray(im.resize((CW, CH), Image.LANCZOS), dtype=np.float32) / 255.0
    fill = down(grown(0.9))
    rim = grown(0.9 + 1.9)
    edge = down(rim)
    shadow = down(rim.filter(ImageFilter.GaussianBlur(2.2 * S)))
    add_mask("cursorfill", fill, OFF, OFF)
    add_mask("cursoredge", edge, OFF, OFF)
    add_mask("cursorglow", np.clip(shadow / max(shadow.max(), 1e-6), 0, 1), OFF - 1, OFF - 2)
    print("  pointer: cursorfill, cursoredge, cursorglow (shadow)")

# About's swarm (ui/about.c, EGG_*): its clicks, one quiet track the menu starts with vf-play
# (luxvol decides the loudness). The times mirror the choreography in ui/about.c.
EGG_CLICKS = ([2300, 3100, 2400, 3000] + [3100 + 110 * i for i in range(8)] + [4100, 4300] +
              [3000 + 240 * j for j in range(5)] + [3160 + 240 * j for j in range(5)] +
              [5200] + [5200 + 70 * j for j in range(7)] + [5300 + 170 * j for j in range(6)] + [5000, 5700])
EGG_TICKS = [4200 + 45 * i for i in range(32)]

def build_egg_wav(path):
    import wave
    sr, n = 48000, 48000 * 10
    out = np.zeros(n, np.float32)
    def click(t_ms, amp, f):
        i = int(sr * t_ms / 1000); m = np.arange(int(sr * 0.012))
        env = np.exp(-m / (sr * 0.0018)); seg = amp * env * np.sin(2 * math.pi * f * m / sr)
        out[i:i + len(seg)] += seg[:max(0, n - i)]
    for t in EGG_CLICKS: click(t, 0.10, 2400)
    for t in EGG_TICKS: click(t, 0.04, 3200)
    st = np.stack([out, np.roll(out, 24)], axis=1)
    w = wave.open(path, "wb"); w.setnchannels(2); w.setsampwidth(2); w.setframerate(sr)
    w.writeframes((np.clip(st, -1, 1) * 32767).astype("<i2").tobytes()); w.close()
    print("  egg.wav: %d clicks, %d ticks (peak 0.1 FS: very quiet)" % (len(EGG_CLICKS), len(EGG_TICKS)))

def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "luxmenu.dat")
    print("fonts:"); [build_font(*f) for f in FONTS]
    print("masks and sprites:"); build_icons(); build_sprites()
    print("plane stills:"); build_stills()
    print("intro:"); build_intro()
    print("pointer and swarm:"); build_cursor(); build_egg_wav(os.path.join(HERE, "egg.wav"))
    # LMD2: an index first (kind, name, offset, raw, stored, flags; 44 bytes each), then the
    # blocks: the menu reads the index at start and each block only when it is first used
    off = 8 + 44 * len(blocks); index = b""; body = b""
    for head, raw, flags, stored in blocks:
        index += head + struct.pack("<IIII", off + len(body), raw, len(stored), flags)
        body += stored
    data = b"LMD2" + struct.pack("<I", len(blocks)) + index + body
    open(out, "wb").write(data)
    print("wrote %s: %d blocks, %d bytes" % (out, len(blocks), len(data)))

if __name__ == "__main__":
    main()
