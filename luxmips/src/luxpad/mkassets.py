#!/usr/bin/env python3
"""Assets for luxpad (controller setup): the controller drawing, the instruction lines and the step
table, packed into luxpad.dat, and the lines in every other LuxMenu language, one pack each in
luxpad-lang/<code>.lpt next to it (luxpad.c reads the system language's pack). Rendered on the laptop (anti-aliased)
so the projector only blits. The words are lang/<code>.lang (English is the master). Format (little
endian): "LPD1", u32 count of blocks, then blocks (luxpad.c load() reads them in this order):
  'I' u16 w h, w*h*4 BGRA        controller image
  'T' u16 w h, w*h alpha          a text line (English)
  'S' u16 x y r kind              a step: highlight centre/radius in image coords, kind 0 key 1 axis
A pack: "LPT1", u32 count, then for each line in the order of the 'T' blocks (title, done, footer,
the steps) 'R' u16 w h, u32 n, n bytes: the alpha row by row, run-length coded (a byte b < 64 is
b + 1 empty pixels, 64 <= b < 128 is b - 63 opaque pixels, b >= 128 is b - 127 alpha bytes that
follow; every row starts a new run).
"""
import os, struct, sys
from PIL import Image, ImageDraw, ImageFont
from fontTools.ttLib import TTFont

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools"))
import luxi18n                                            # noqa: E402

S = 3                          # supersampling
W, H = 760, 430
# Font notice: what this writes embeds glyphs of the fonts below; a binary or image built from it carries licenses/ (FONTS.md).
FONT = "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf"
LINE, FILL, AMBER = (200, 196, 190, 255), (26, 28, 32, 255), (255, 180, 40, 255)

img = Image.new("RGBA", (W * S, H * S), (0, 0, 0, 0))
d = ImageDraw.Draw(img)
def s(*v): return [int(x * S) for x in v]
def rr(box, r, fill=FILL, w=3): d.rounded_rectangle(s(*box), radius=r * S, fill=fill, outline=LINE, width=w * S)
def circ(c, r, fill=FILL, w=3): d.ellipse(s(c[0] - r, c[1] - r, c[0] + r, c[1] + r), fill=fill, outline=LINE, width=w * S)

# triggers and shoulder buttons behind the body
rr((165, 16, 255, 52), 14); rr((505, 16, 595, 52), 14)
rr((150, 58, 272, 84), 12); rr((488, 58, 610, 84), 12)
# body: grips + middle
d.ellipse(s(85, 150, 300, 420), fill=FILL, outline=LINE, width=3 * S)
d.ellipse(s(460, 150, 675, 420), fill=FILL, outline=LINE, width=3 * S)
d.rounded_rectangle(s(120, 80, 640, 320), radius=90 * S, fill=FILL, outline=LINE, width=3 * S)
d.rounded_rectangle(s(122, 82, 638, 318), radius=88 * S, fill=FILL)          # hide inner grip arcs
d.ellipse(s(88, 153, 297, 417), fill=FILL); d.ellipse(s(463, 153, 672, 417), fill=FILL)
d.rounded_rectangle(s(122, 82, 638, 318), radius=88 * S, outline=None, fill=None)
rr((268, 92, 492, 216), 18, fill=(36, 38, 44, 255))                          # touchpad
circ((240, 124), 9); circ((520, 124), 9)                                      # create / options
circ((380, 252), 15)                                                          # PS
for dx, dy in ((0, -1), (0, 1), (-1, 0), (1, 0)):                             # d-pad
    cx, cy = 200 + dx * 26, 190 + dy * 26
    rr((cx - 13, cy - 13, cx + 13, cy + 13), 5)
for (cx, cy), sym in (((560, 150), "tri"), ((600, 190), "cir"), ((560, 230), "x"), ((520, 190), "sq")):
    circ((cx, cy), 18)
    if sym == "tri": d.polygon(s(cx, cy - 8, cx - 8, cy + 6, cx + 8, cy + 6), outline=LINE, width=2 * S)
    if sym == "cir": d.ellipse(s(cx - 7, cy - 7, cx + 7, cy + 7), outline=LINE, width=2 * S)
    if sym == "x": d.line(s(cx - 7, cy - 7, cx + 7, cy + 7), fill=LINE, width=2 * S); d.line(s(cx + 7, cy - 7, cx - 7, cy + 7), fill=LINE, width=2 * S)
    if sym == "sq": d.rectangle(s(cx - 7, cy - 7, cx + 7, cy + 7), outline=LINE, width=2 * S)
circ((292, 276), 34); circ((292, 276), 22, fill=(40, 42, 48, 255), w=2)       # sticks
circ((468, 276), 34); circ((468, 276), 22, fill=(40, 42, 48, 255), w=2)
img = img.resize((W, H), Image.LANCZOS)

CATS = luxi18n.load(os.path.join(HERE, "lang"))
EN = CATS["en"][1]
steps = [  # name, x, y, r, kind (0 key, 1 axis); the text is lang/*.lang step.<name>
    ("triangle", 560, 150, 26, 0),
    ("circle", 600, 190, 26, 0),
    ("cross", 560, 230, 26, 0),
    ("square", 520, 190, 26, 0),
    ("l1", 211, 71, 70, 0),
    ("r1", 549, 71, 70, 0),
    ("l2", 210, 34, 56, 0),
    ("r2", 550, 34, 56, 0),
    ("options", 520, 124, 18, 0),
    ("create", 240, 124, 18, 0),
    ("ps", 380, 252, 24, 0),
    ("touchpad", 380, 154, 90, 0),
    ("left_up", 292, 276, 44, 1),
    ("right_right", 468, 276, 44, 1),
    ("dpad_up", 200, 164, 22, 1),
]
font = ImageFont.truetype(FONT, 44)
small = ImageFont.truetype(FONT, 28)
CM_DEJAVU = TTFont(FONT, lazy=True).getBestCmap()
_cmaps = {}

def face_for(cp, size, code):
    """DejaVu Sans Bold where it has the character (Latin, Greek, Cyrillic, Vietnamese), else the bold
    face luxi18n picks for the language (Arabic, Thai, CJK)"""
    if cp in CM_DEJAVU and not (0x600 <= cp <= 0x6FF or 0xFE70 <= cp <= 0xFEFF):   # (DejaVu's Arabic forms do not join)
        return None
    f = luxi18n.face(cp, size, 700, True, (code,))
    key = (f.path, getattr(f, "index", 0))
    if key not in _cmaps:
        _cmaps[key] = TTFont(f.path, fontNumber=key[1], lazy=True).getBestCmap()
    return f if cp in _cmaps[key] else None

def text_mask(t, f, code="en", width=1220):
    """one line; Arabic in visual order (as luxi18n.h shows it), drawn in runs of one face; a line
    wider than the screen is set smaller"""
    size = f.size
    while True:
        m = line_mask(luxi18n.visual(t), size, code)
        if m.width <= width or size <= 20:
            return m
        size -= 2

def line_mask(t, size, code):
    base = ImageFont.truetype(FONT, size)
    runs = []
    for ch in t:
        fo = face_for(ord(ch), size, code) or base
        if runs and runs[-1][0] is fo:
            runs[-1][1] += ch
        else:
            runs.append([fo, ch])
    if len(runs) == 1 and runs[0][0] is base:      # (one face: exactly as before)
        l, tp, r, b = base.getbbox(t)
        m = Image.new("L", (r - l + 4, b - tp + 4), 0)
        ImageDraw.Draw(m).text((2 - l, 2 - tp), t, font=base, fill=255)
        return m
    w = int(sum(fo.getlength(s) for fo, s in runs)) + 4 * size
    m = Image.new("L", (w, 3 * size), 0)
    d, x = ImageDraw.Draw(m), 2 * size
    for fo, s in runs:
        d.text((x, 2 * size), s, font=fo, fill=255, anchor="ls")
        x += fo.getlength(s)
    x0, y0, x1, y1 = m.getbbox()
    return m.crop((x0 - 2, y0 - 2, x1 + 2, y1 + 2))

def rle(m):
    a, out = m.tobytes(), bytearray()
    for y in range(m.height):
        row, x = a[y * m.width:(y + 1) * m.width], 0
        while x < m.width:
            n = 1
            if row[x] in (0, 255):
                while x + n < m.width and row[x + n] == row[x] and n < 64:
                    n += 1
                out.append(n - 1 + (64 if row[x] else 0))
            else:
                while x + n < m.width and row[x + n] not in (0, 255) and n < 128:
                    n += 1
                out.append(127 + n)
                out += row[x:x + n]
            x += n
    return bytes(out)

def lines(code):
    s = CATS[code][1]
    return [(s["title"], font), (s["done"], font), (s["footer"], small)] + [(s["step." + n], font) for n, *_ in steps]

out = [b"LPD1"]
blocks = []
def add(kind, payload): blocks.append(kind + payload)
bgra = img.tobytes("raw", "BGRA")
add(b"I", struct.pack("<HH", W, H) + bgra)
# the title, the done line and the footer, in the order luxpad.c expects them
en = lines("en")
for t, f in en[:3]:
    m = text_mask(t, f); add(b"T", struct.pack("<HH", *m.size) + m.tobytes())
for (name, x, y, r, k), (t, f) in zip(steps, en[3:]):
    m = text_mask(t, f); add(b"T", struct.pack("<HH", *m.size) + m.tobytes())
    add(b"S", struct.pack("<HHHH", x, y, r, k) + name.encode().ljust(16, b"\0"))
data = b"LPD1" + struct.pack("<I", len(blocks)) + b"".join(blocks)
open(os.path.join(HERE, "luxpad.dat"), "wb").write(data)
prev = Image.new("RGB", (W, H), (12, 14, 16)); prev.paste(img, (0, 0), img); prev.save(os.path.join(HERE, "controller-preview.png"))
print("luxpad.dat", len(data), "bytes,", len(steps), "steps")
os.makedirs(os.path.join(HERE, "luxpad-lang"), exist_ok=True)
total = 0
for code, _, _ in luxi18n.languages():
    if code == "en" or code not in CATS:
        continue
    out = []
    for t, f in lines(code):
        m = text_mask(t, f, code)
        z = rle(m)
        out.append(b"R" + struct.pack("<HHI", m.width, m.height, len(z)) + z)
    pack = b"LPT1" + struct.pack("<I", len(out)) + b"".join(out)
    open(os.path.join(HERE, "luxpad-lang", code + ".lpt"), "wb").write(pack)
    total += len(pack)
print("luxpad-lang/*.lpt: %d languages, %d bytes" % (len(CATS) - 1, total))
