#!/usr/bin/env python3
"""LuxTerm assets: builds luxterm.dat from the design generator (luxmips/tools/design/luxmenu_mock.py).

Everything is rendered the way the generator renders it (Pillow with raqm, 3x supersampling, box
reduction), so the projector draws the same pixels as the mockups without a font engine:

  U*    interface glyph atlases (Inter at the design's sizes and cuts, Adwaita Mono 22 and 24):
        8-bit coverage, cropped, advance and kerning pairs measured with raqm, tabular digits
  TL/TM terminal atlases, cell L 13x26 and M 11x23, Adwaita Mono Regular and Bold, one full
        cell per glyph (box drawing, blocks and braille are drawn per cell on the device)
  SOFT  the waiting screen's soft light (the generator's video-plane content: lens halos, beam
        glow, the cone onto the QR card, the card's spill, the accent wash) at 640x360 RGB;
        upscaled 2x with dither on the device, the crisp layer is drawn over it
  WIFI  the status line's Wi-Fi icon as a coverage mask
  TABS  ramps for the soft light of the pane screens (spill of the lit header, invitation glow)

Every language: the interface atlases also carry the glyphs of luxterm's catalogs (lang/*.lang) and of
the kb.* words of LuxMenu's catalogs (the on-screen keyboard, luxmenu/keyboard.c, draws them here):
Latin, Greek and Cyrillic in Inter as before, Arabic (presentation forms), Thai and CJK in the faces
luxmips/tools/luxi18n.py picks, rendered the same way. Each atlas gets only the words drawn in it.

Usage: mkassets.py OUT.dat   (Pillow with raqm, numpy, scipy, fontTools; the fonts of design 5, Noto)
"""
import os, sys, struct, math
import numpy as np
from PIL import Image, ImageDraw
from fontTools.ttLib import TTFont

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "../../tools/design"))
import luxmenu_mock as M                                  # noqa: E402
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools"))
import luxi18n                                            # noqa: E402

SS = M.SS
assert SS == 3, "the atlases are reduced 3:1 like the generator"

# ---------------------------------------------------------------- character sets
ASCII = list(range(0x20, 0x7F))
LATIN1 = list(range(0xA0, 0x100))
CYR = list(range(0x400, 0x460)) + [0x490, 0x491]
PUNCT = [0x2010, 0x2011, 0x2012, 0x2013, 0x2014, 0x2015, 0x2018, 0x2019, 0x201A, 0x201C, 0x201D, 0x201E,
         0x2020, 0x2021, 0x2022, 0x2026, 0x2030, 0x2032, 0x2033, 0x2039, 0x203A, 0x203C, 0x20AC, 0x20BD,
         0x2116, 0x2122, 0x2190, 0x2191, 0x2192, 0x2193, 0x2194, 0x2195, 0x21B5, 0x2212, 0x2219, 0x221A,
         0x221E, 0x2248, 0x2260, 0x2264, 0x2265, 0x2318, 0x23CE, 0x25A0, 0x25A1, 0x25AA, 0x25AB, 0x25B2,
         0x25B6, 0x25BA, 0x25BC, 0x25C0, 0x25C4, 0x25C6, 0x25CB, 0x25CF, 0x25E6, 0x2605, 0x2606, 0x2713,
         0x2714, 0x2717, 0x2718, 0xFFFD, 0xE0B0, 0xE0B1, 0xE0B2, 0xE0B3]
UI_PUNCT = [0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2026, 0x2192, 0x2190, 0x2212]

def cmap(path):
    return TTFont(path, lazy=True).getBestCmap()

CM_INTER = cmap(M.INTER)
CM_MONO = cmap(M.FONTS["mono"])
CM_MONOB = cmap(M.FONTS["mono-b"])

# ---------------------------------------------------------------- interface fonts
# (tag, face, size, weight, charset, kerning). Weights as the generator maps them: 420 / 620.
UI_FONTS = [
    ("U18B", "inter", 18, 620, [c for c in ASCII if not 0x61 <= c <= 0x7A] + [0xB7, 0xD7] + list(range(0x410, 0x430)) + [0x401], False),
    ("U22R", "inter", 22, 420, ASCII + LATIN1 + CYR + UI_PUNCT, True),
    ("U22B", "inter", 22, 620, ASCII + LATIN1 + CYR + UI_PUNCT, True),
    ("U24R", "inter", 24, 420, ASCII + LATIN1 + CYR + UI_PUNCT, True),
    ("U28B", "inter", 28, 620, list(range(0x30, 0x3B)) + [0x20], False),
    ("U36B", "inter", 36, 620, ASCII + UI_PUNCT, True),
    ("U52B", "inter", 52, 620, ASCII + UI_PUNCT, True),
    ("UM22", "mono", 22, 0, ASCII + LATIN1 + [0x2026, 0x2014], False),
    ("UM24", "mono", 24, 0, ASCII + LATIN1 + [0x2026], False),
]
DIGITS = set(range(0x30, 0x3A))

# ---------------------------------------------------------------- the words of every language
def words(keys, kb=False):
    """{code point: languages} of the values of keys (prefixes ending in ".", or whole keys) in luxterm's
    catalogs, and with kb of the kb.* values of LuxMenu's catalogs; Arabic as luxi18n.h draws it"""
    need = {}
    sel = lambda k, ks: any(k.startswith(p) if p.endswith(".") else k == p for p in ks)
    cats = [(luxi18n.load(os.path.join(HERE, "lang")), keys)] + ([(luxi18n.load(luxi18n.MENU_LANG), ["kb."])] if kb else [])
    for cat, ks in cats:
        for code, (_, s) in cat.items():
            for k, v in s.items():
                if sel(k, ks):
                    for ch in luxi18n.visual(v.replace("\\n", " ")):
                        if ord(ch) >= 0x20:
                            need.setdefault(ord(ch), set()).add(code)
    return need

ALL = ["title", "subtitle", "wait.", "hint.", "sess.", "invite.", "local.", "editor."]
CAPS_KEYS = ["wait.caps", "wait.caps_nonet", "wait.laptop", "invite.caps"]
EXTRA = {                       # atlas -> the words drawn in it (wall.c, keyboard_graphics.h)
    "U18B": words(CAPS_KEYS),
    "U22R": words(ALL, kb=True), "U22B": words(ALL, kb=True), "U24R": words(ALL, kb=True),
    "U36B": words(["title", "wait.hero", "wait.hero_nonet"]),
    "U52B": words(["wait.hero", "wait.hero_nonet", "editor.hidden", "editor.input"], kb=True),
}
_cmaps = {}

def other_face(cp, size, wt, langs):
    """the luxi18n face for a character Inter does not have (at the supersampled size), or None"""
    f = luxi18n.face(cp, size * SS, wt, wt >= 600, langs)
    key = (f.path, getattr(f, "index", 0))
    if key not in _cmaps:
        _cmaps[key] = TTFont(f.path, fontNumber=key[1], lazy=True).getBestCmap()
    return f if cp in _cmaps[key] else None

def feat_for(face, cp):
    return ["tnum"] if face == "inter" and cp in DIGITS else None

def glyph_bitmap(f, ch, feat):
    """Coverage of one glyph drawn with its origin on a whole pixel, as the generator draws text."""
    l, t, r, b = f.getbbox(ch, anchor="ls", features=feat)
    pad = 2
    x0 = math.floor(l / SS) - pad; y0 = math.floor(t / SS) - pad
    x1 = math.ceil(r / SS) + pad; y1 = math.ceil(b / SS) + pad
    w, h = x1 - x0, y1 - y0
    img = Image.new("L", (w * SS, h * SS), 0)
    ImageDraw.Draw(img).text((-x0 * SS, -y0 * SS), ch, font=f, fill=255, anchor="ls", features=feat)
    a = np.asarray(img.reduce(SS))
    ys, xs = np.nonzero(a)
    if len(xs) == 0:
        return 0, 0, 0, 0, b""
    cx0, cx1, cy0, cy1 = xs.min(), xs.max() + 1, ys.min(), ys.max() + 1
    crop = a[cy0:cy1, cx0:cx1]
    return int(crop.shape[1]), int(crop.shape[0]), int(x0 + cx0), int(y0 + cy0), crop.astype(np.uint8).tobytes()

def ui_font(face, size, wt, charset, kern, extra=None):
    f = M.font(face, size, wt)
    cm = CM_INTER if face == "inter" else CM_MONO
    faces = {c: f for c in set(charset) if c in cm or c == 0x20}
    for c, langs in (extra or {}).items():
        if c not in faces:
            fo = f if c in cm else other_face(c, size, wt, langs)
            if fo:
                faces[c] = fo
    cps = sorted(faces)
    glyphs, bitmaps, off = [], [], 0
    adv = {}
    for cp in cps:
        ch = chr(cp); feat = feat_for(face, cp) if faces[cp] is f else None
        a = faces[cp].getlength(ch, features=feat) / SS
        adv[cp] = a
        w, h, left, top, bm = glyph_bitmap(faces[cp], ch, feat)
        glyphs.append((cp, int(round(a * 64)), w, h, left, top, off))
        bitmaps.append(bm); off += len(bm)
    kerns = []
    if kern:
        letters = [c for c in cps if c not in DIGITS and (0x21 <= c < 0x7F or 0x410 <= c < 0x450)]
        idx = {c: i for i, c in enumerate(cps)}
        for a in letters:
            la = f.getlength(chr(a))
            for b in letters:
                k = f.getlength(chr(a) + chr(b)) - la - f.getlength(chr(b))
                kq = int(round(k / SS * 64))
                if kq:
                    kerns.append((idx[a], idx[b], kq))
        kerns.sort()
    asc, desc = f.getmetrics()
    hdr = struct.pack("<HHHhhH", size, len(cps), len(kerns), int(round(asc / SS)), int(round(desc / SS)), 0)
    gt = b"".join(struct.pack("<IhBBbbHI", cp, a, w, h, l, t, 0, o) for cp, a, w, h, l, t, o in glyphs)
    kt = b"".join(struct.pack("<HHhH", a, b, k, 0) for a, b, k in kerns)
    base = len(hdr) + len(gt) + len(kt)
    # bitmap offsets are relative to the entry start
    gt = b"".join(struct.pack("<IhBBbbHI", cp, a, w, h, l, t, 0, o + base) for cp, a, w, h, l, t, o in glyphs)
    return hdr + gt + kt + b"".join(bitmaps), len(cps), len(kerns)

# ---------------------------------------------------------------- terminal atlases
TERM_SET = ASCII + LATIN1 + CYR + PUNCT + list(range(0x25A0, 0x2600)) + list(range(0x2190, 0x219A)) + list(range(0x21B0, 0x21BC)) + list(range(0x21D0, 0x21D6))

def term_atlas(cw, ch):
    fr, fb = M.font("mono", cw / .6, 400), M.font("mono-b", cw / .6, 700)
    base = M.cell_base(cw, ch)
    cps = sorted(c for c in set(TERM_SET) if c in CM_MONO and c in CM_MONOB)
    def cell(f, cp):
        img = Image.new("L", (cw * SS, ch * SS), 0)
        ImageDraw.Draw(img).text((0, base * SS), chr(cp), font=f, fill=255, anchor="ls")
        return np.asarray(img.reduce(SS)).astype(np.uint8).tobytes()
    reg = b"".join(cell(fr, c) for c in cps)
    bold = b"".join(cell(fb, c) for c in cps)
    hdr = struct.pack("<HHHH", cw, ch, len(cps), base)
    return hdr + b"".join(struct.pack("<I", c) for c in cps) + reg + bold, len(cps)

# ---------------------------------------------------------------- soft light of the waiting screen
def soft_waiting():
    pl, _ui = M.term_wait()
    a = M._resize(np.clip(pl.acc, 0, 1).astype(np.float32), (M.W // 2, M.H // 2), Image.LANCZOS)
    q = np.clip(np.round(a * 255), 0, 255).astype(np.uint8)
    return struct.pack("<HH", q.shape[1], q.shape[0]) + q.tobytes(), q

# ---------------------------------------------------------------- Wi-Fi icon (status line)
def wifi_mask():
    ui = M.UI()
    cx, cy = 100, 100
    M.icon(ui, "wifi", cx, cy, 9.5, M.DIM)
    ui.flush()
    a = (ui.a * 255 + .5).astype(np.uint8)
    ys, xs = np.nonzero(a)
    x0, x1, y0, y1 = xs.min(), xs.max() + 1, ys.min(), ys.max() + 1
    m = a[y0:y1, x0:x1]
    return struct.pack("<HHhh", m.shape[1], m.shape[0], int(x0 - cx), int(y0 - cy)) + m.tobytes()

# ---------------------------------------------------------------- ramps
def tables():
    """R(d) = share of a blurred step at distance d (pixel centres), 12 bit, d = -128..127,
    for the generator's two plane blurs (24 = lit header spill, 22 = invitation glow), and the
    focus plate's vertical ramp (linspace(0, 1, 40) ** 1.7, 8 bit)."""
    out = b""
    for sigma in (24.0, 22.0):
        r = [int(round(4096 * 0.5 * (1 + math.erf((d + 0.5) / (sigma * math.sqrt(2)))))) for d in range(-128, 128)]
        out += struct.pack("<256H", *r)
    v = np.linspace(0, 1, 40) ** 1.7
    out += bytes(int(round(x * 255)) for x in v) + bytes(24)
    return out

# ---------------------------------------------------------------- container
def main(out):
    entries = []
    for tag, face, size, wt, cs, kern in UI_FONTS:
        data, ng, nk = ui_font(face, size, wt, cs, kern, EXTRA.get(tag))
        entries.append((tag, data)); print("%s  %3d glyphs  %4d kerning pairs  %6d B" % (tag, ng, nk, len(data)))
    for tag, (cw, ch) in (("TL  ", (13, 26)), ("TM  ", (11, 23))):
        data, ng = term_atlas(cw, ch)
        entries.append((tag, data)); print("%s  %3d glyphs x 2 cuts, cell %dx%d  %6d B" % (tag, ng, cw, ch, len(data)))
    soft, q = soft_waiting()
    entries.append(("SOFT", soft)); print("SOFT  640x360 RGB  %d B" % len(soft))
    Image.fromarray(q).save(os.path.join(HERE, "sim", "soft-waiting.png"))
    entries.append(("WIFI", wifi_mask()))
    entries.append(("TABS", tables()))
    hdr_len = 12 + 12 * len(entries)
    blob, table, off = b"", b"", hdr_len
    for tag, data in entries:
        data += bytes((-len(data)) % 4)
        table += tag.encode()[:4].ljust(4) + struct.pack("<II", off, len(data))
        blob += data; off += len(data)
    with open(out, "wb") as f:
        f.write(b"LXTD" + struct.pack("<II", 1, len(entries)) + table + blob)
    print("%s: %d bytes" % (out, off))

if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "luxterm.dat"))
