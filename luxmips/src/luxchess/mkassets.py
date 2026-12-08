#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""luxchess assets -> assets.c and one glyph pack per language, lang/<code>.lcf.

assets.c: Inter glyph bitmaps (8-bit coverage) at the sizes the UI uses for the linked character
set (ASCII, Russian Cyrillic, a few symbols), the English texts of lang/en.lang (shown when no
catalog is installed) and the cburnett chess pieces (GPLv2+, Colin M.L. Burnett; via lichess) as
premultiplied ARGB.
lang/<code>.lcf: the glyphs a language's catalog needs beyond the linked set, at the same sizes;
luxchess loads the pack of the system language only (gfx.c, glyphs_load). Inter draws Latin, Greek
and Cyrillic; Noto Sans Arabic, Thai and CJK (with the language's regional forms) the rest, chosen
by luxmips/tools/luxi18n.py as LuxMenu does. Arabic is drawn in the shaped presentation forms that
luxi18n.h's LX() returns; Thai marks that need another place than the font's default (no shaping
engine on the projector) get their own moved glyphs (thai_marks). A character missing from its
font stops the build.
The projector runs no font engine and no SVG renderer: everything is drawn here.
usage: mkassets.py InterVariable.ttf PIECES_DIR assets.c LANG_DIR   (the types are in gfx.h)"""
import glob, os, struct, subprocess, sys, tempfile
from PIL import Image, ImageDraw, ImageFont

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools"))
import luxi18n  # noqa: E402

font_path, pieces_dir, out_path, lang_dir = sys.argv[1:5]

CHARS = sorted(set(list(range(32, 127)) + [0x401] + list(range(0x410, 0x450)) + [0x451] +
                   [0x2026, 0x2014, 0x2013, 0xB7, 0xAB, 0xBB, 0x2190, 0x2192, 0x2191, 0x2193, 0xD7, 0x2116, 0xBD]))  # sorted: the UI looks glyphs up by binary search
FONTS = [("f14", 14, 650), ("f16", 16, 650), ("f20", 20, 430), ("f24", 24, 500),
         ("f28", 28, 620), ("f44", 44, 640)]
PIECES = ["wP", "wN", "wB", "wR", "wQ", "wK", "bP", "bN", "bB", "bR", "bQ", "bK"]
SIZES = [("piece80", 80), ("piece30", 30)]
PACK_FONTS = [f for f in FONTS if f[0] != "f14"]  # the UI draws no text in f14
THAI_MARKS = {0x0E31} | set(range(0x0E34, 0x0E3B)) | set(range(0x0E47, 0x0E4F))  # drawn over the letter before
THAI_TALL = {0x0E1B, 0x0E1D, 0x0E1F, 0x0E2C}  # consonants with a stem above the line
THAI_UPPER = {0x0E31, 0x0E34, 0x0E35, 0x0E36, 0x0E37, 0x0E47, 0x0E4D}
THAI_TONE = set(range(0x0E48, 0x0E4D))


def thai_marks(text):
    """Thai marks whose place in the font (no shaping engine here) does not suit become private-use
    characters drawn in the right place: 0xF000 + variant * 0x80 + (mark - 0xE00); variant 1: left of
    a tall consonant's stem, 2: a tone mark raised over an upper vowel or SARA AM's ring, 3: both.
    The same rule as thai_marks() in strings.c."""
    cps, out, tall, upper = [ord(c) for c in text], [], 0, 0
    for i, cp in enumerate(cps):
        if 0x0E01 <= cp <= 0x0E2E:
            tall, upper = cp in THAI_TALL, 0
        elif cp in THAI_UPPER or cp in THAI_TONE:
            v = 1 if tall else 0
            if cp in THAI_TONE and (upper or (i + 1 < len(cps) and cps[i + 1] == 0x0E33)):
                v |= 2
            upper |= cp in THAI_UPPER
            if v:
                cp = 0xF000 + v * 0x80 + cp - 0x0E00
        elif not 0x0E38 <= cp <= 0x0E3A:
            tall = upper = 0
        out.append(chr(cp))
    return "".join(out)


def thai_variant(f, cp):
    """raster() of a private-use Thai mark of thai_marks(): the mark moved left and/or up"""
    v, mark = (cp - 0xF000) >> 7, 0x0E00 + (cp & 0x7F)
    l, t, w, h, adv64, bm = raster(f, mark, True)
    gap = max(1, f.size // 14)
    if v & 1:  # end left of the stems of the tall consonants (the mark is drawn left of the pen)
        top = f.getbbox(chr(0x0E1A), anchor="ls")[1]  # BO BAIMAI: no stem
        edge = 0
        for c in THAI_TALL:
            img = Image.new("L", (f.size * 2, f.size * 2), 0)
            ImageDraw.Draw(img).text((0, f.size), chr(c), font=f, fill=255, anchor="ls")
            cols = [x for x in range(img.width) for y in range(0, f.size + top - gap) if img.getpixel((x, y)) > 60]
            if cols:
                edge = min(edge, min(cols) - f.getlength(chr(c)))
        l = min(l, int(edge) - gap - w)
    if v & 2:  # above the highest upper vowel and SARA AM's ring
        tops = [raster(f, c, True)[1] for c in THAI_UPPER - {0x0E4D} | {0x0E33}]
        t = min(t, min(tops) - gap - h)
    return l, t, w, h, adv64, bm


def font(size, weight):
    f = ImageFont.truetype(font_path, size)
    try:
        vals = []
        for a in f.get_variation_axes():
            name = a.get("name", b"")
            name = name.decode() if isinstance(name, bytes) else str(name)
            if "eight" in name:
                vals.append(weight)
            elif "ptical" in name:
                vals.append(max(a["minimum"], min(a["maximum"], size)))
            else:
                vals.append(a.get("default", a["minimum"]))
        f.set_variation_by_axes(vals)
    except Exception as e:  # a static font: use it as it is
        print("  (no variations: %s)" % e)
    return f


_cmaps = {}


def has_glyph(f, cp):
    """does the font file behind PIL font f map cp (else PIL would draw its empty box)"""
    key = (f.path, getattr(f, "index", 0))
    if key not in _cmaps:
        from fontTools.ttLib import TTFont
        _cmaps[key] = set(TTFont(key[0], fontNumber=key[1], lazy=True).getBestCmap())
    return cp in _cmaps[key]


def raster(f, cp, trim=False):
    """(bx, by, w, h, adv64, coverage bytes) of cp in f, the pen on the baseline; trim: only the
    inked part (PIL's box reaches down to the baseline and back to the pen, empty for marks)"""
    ch = chr(cp)
    adv64 = int(round(f.getlength(ch) * 64))
    if cp in THAI_MARKS:
        adv64 = 0
    l, t, r, b = f.getbbox(ch, anchor="ls")
    w, h = max(0, r - l), max(0, b - t)
    bits = b""
    if w and h:
        img = Image.new("L", (w, h), 0)
        ImageDraw.Draw(img).text((-l, -t), ch, font=f, fill=255, anchor="ls")
        ink = img.getbbox() if trim else (0, 0, w, h)
        if not ink:
            return 0, 0, 0, 0, adv64, b""
        img = img.crop(ink)
        l, t, w, h = l + ink[0], t + ink[1], img.width, img.height
        bits = img.tobytes()
    return l, t, w, h, adv64, bits


def emit_bytes(name, data):
    lines = []
    for i in range(0, len(data), 24):
        lines.append(",".join(str(b) for b in data[i:i + 24]))
    return "static const uint8_t %s[%d] = {\n%s\n};\n" % (name, max(len(data), 1), ",\n".join(lines) or "0")


def c_string(s):
    out = []
    for b in s.encode("utf-8"):
        if b in (0x22, 0x5c):
            out.append("\\" + chr(b))
        elif b == 10:
            out.append("\\n")
        elif 32 <= b < 127:
            out.append(chr(b))
        else:
            out.append("\\%03o" % b)
    return '"' + "".join(out) + '"'


out = ["/* generated by mkassets.py: do not edit */",
       '#include "gfx.h"', ""]

for name, size, weight in FONTS:
    f = font(size, weight)
    ascent, descent = f.getmetrics()
    bits = bytearray()
    glyphs = []
    for cp in CHARS:
        l, t, w, h, adv64, bm = raster(f, cp)
        glyphs.append((cp, l, t, w, h, adv64, len(bits)))
        bits += bm
    out.append(emit_bytes(name + "_bits", bits))
    out.append("static const struct lc_glyph %s_g[%d] = {" % (name, len(glyphs)))
    out.append(",\n".join("{%d,%d,%d,%d,%d,%d,%d}" % g for g in glyphs))
    out.append("};")
    out.append("struct lc_font %s = { %d, %d, %d, %d, %s_g, %s_bits, 0, 0, 0 };\n" %
               (name, size, ascent, descent, len(glyphs), name, name))
    print("  font %s: %d glyphs, %d bytes" % (name, len(glyphs), len(bits)))

# the English texts, shown when no catalog can be read
problems = luxi18n.check(lang_dir)
if problems:
    sys.exit("mkassets: %s" % "; ".join(problems[:5]))
_, en = luxi18n.parse(os.path.join(lang_dir, "en.lang"))
out.append("const char *const lc_en[][2] = {")
out.append(",\n".join("\t{ %s, %s }" % (c_string(k), c_string(v)) for k, v in sorted(en.items())))
out.append("};")
out.append("const int lc_en_n = %d;\n" % len(en))
print("  texts: %d English" % len(en))

for name, size in SIZES:
    out.append("const uint32_t %s[12][%d] = {" % (name, size * size))
    rows = []
    for p in PIECES:
        with tempfile.NamedTemporaryFile(suffix=".png") as tmp:
            subprocess.run(["rsvg-convert", "-w", str(size), "-h", str(size), "-o", tmp.name,
                            os.path.join(pieces_dir, p + ".svg")], check=True)
            img = Image.open(tmp.name).convert("RGBA")
        px = []
        raw = img.tobytes()
        for i in range(0, len(raw), 4):
            r, g, b, a = raw[i], raw[i + 1], raw[i + 2], raw[i + 3]
            px.append("0x%08x" % ((a << 24) | ((r * a + 127) // 255 << 16) | ((g * a + 127) // 255 << 8) | ((b * a + 127) // 255)))
        rows.append("{" + ",".join(px) + "}")
    out.append(",\n".join(rows))
    out.append("};\n")
    print("  pieces %s: %dx%d" % (name, size, size))

with open(out_path, "w") as fh:
    fh.write("\n".join(out))

# ---- glyph packs: "LCG1", u32 fonts; per font: u16 size, u16 glyphs, u32 bitmap bytes, the
# glyphs as struct lc_glyph (20 bytes: u32 cp, s16 bx, s16 by, u16 w, u16 h, s32 adv64, u32 off),
# the bitmaps, zeros to a multiple of 4. Little endian, like the projector.
inter = {size: font(size, weight) for _, size, weight in FONTS}
base = set(CHARS)
cats = luxi18n.load(lang_dir)
total = 0
for code, _, _ in luxi18n.languages():
    path = os.path.join(lang_dir, code + ".lcf")
    need = {ord(ch) for v in cats[code][1].values() for ch in thai_marks(luxi18n.visual(v)) if ord(ch) >= 32}
    cps = sorted(cp for cp in need if cp not in base)
    if not cps:
        if os.path.exists(path):
            os.unlink(path)
        continue
    blob = bytearray(b"LCG1" + struct.pack("<I", len(PACK_FONTS)))
    for _, size, weight in PACK_FONTS:
        recs, bits = bytearray(), bytearray()
        for cp in cps:
            src = 0x0E00 + (cp & 0x7F) if 0xF080 <= cp < 0xF200 else cp  # thai_marks()
            f = luxi18n.face(src, size, weight, weight >= 600, {code})
            if f.path == luxi18n.FONT_INTER:
                f = inter[size]  # the linked glyphs' exact Inter instance
            if not has_glyph(f, src):
                sys.exit("mkassets: %s needs U+%04X, which %s lacks" % (code, src, os.path.basename(f.path)))
            l, t, w, h, adv64, bm = thai_variant(f, cp) if src != cp else raster(f, cp, True)
            recs += struct.pack("<IhhHHiI", cp, l, t, w, h, adv64, len(bits))
            bits += bm
        blob += struct.pack("<HHI", size, len(cps), len(bits)) + recs + bits
        blob += b"\0" * (-len(blob) % 4)
    with open(path, "wb") as fh:
        fh.write(blob)
    total += len(blob)
    print("  pack %s: %d glyphs, %d bytes" % (code, len(cps), len(blob)))
for stale in glob.glob(os.path.join(lang_dir, "*.lcf")):
    if os.path.basename(stale)[:-4] not in {c for c, _, _ in luxi18n.languages()}:
        os.unlink(stale)
print("  packs: %d bytes" % total)
