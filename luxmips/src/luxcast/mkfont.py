#!/usr/bin/env python3
"""Glyph atlases for lxui: luxcastd's screens and the overlay that luxplay, luxyoutube, luxdlna,
luxmiracast and the AirPlay renderers draw over a cast (prompt screens, info line, player band).

Same faces and cuts as the LuxMenu design (luxmips/tools/design/luxmenu_mock.py): Inter variable,
Regular 420 and SemiBold 620, optical size = pixel size (capped 14..32). Glyphs are rendered at 3x
and box-filtered down, like the design's supersampling, into 8-bit coverage; the PIN font uses
tabular figures.

What each font carries comes from the translation catalogs of the programs that draw through lxui
(CATALOGS, every language; luxmips/tools/luxi18n.py reads them). A key's role says where it is
drawn: a "caps" part (pair.caps) is a CAPS header, upper-cased; a "title" part (dlna.ask.title) is
a 52 px title (or 28 px when too wide); "web.*" texts are only for the phone's browser; anything
else is body text (22 px, 22 px semibold, 28 px).

  lxfont.h   built in to every program: Latin-1 and Cyrillic in the body faces (video titles and
             device names are arbitrary text), ASCII in the CAPS and title faces, plus what the
             English texts need; LXF_UPPER (lower -> upper case) for the CAPS headers
  PACK_DIR/<code>.lxp   per language: the glyphs its texts need beyond that, in each face (CJK in
             the language's regional variant, Thai, Arabic as shaped; Greek, Vietnamese, Polish...),
             and for the body faces the whole alphabet of the language (SCRIPT), so titles in it
             show too. lxui maps the current language's pack read-only (format in lxui.c).

Usage: mkfont.py lxfont.h [PACK_DIR]
"""
import os
import struct
import sys
import unicodedata
import numpy as np
from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(SRC, "..", "tools"))
import luxi18n  # noqa: E402

# Font notice: what this writes embeds glyphs of the fonts below; a binary or image built from it carries licenses/ (FONTS.md).
INTER = luxi18n.FONT_INTER
SS = 3
CATALOGS = [os.path.join(SRC, d, "lang") for d in ("luxcast", "luxyoutube", "luxdlna", "luxmiracast", "luxairplay")]

ASCII = {chr(c) for c in range(0x20, 0x7f)}
LATIN1 = ASCII | {chr(c) for c in range(0xa0, 0x100)}
CYRILLIC = {chr(c) for c in range(0x401, 0x460)} | {"Ґ", "ґ"}
GREEK = {chr(c) for c in range(0x384, 0x3cf) if unicodedata.category(chr(c)) != "Cn"}
LATIN_EXT = {chr(c) for c in range(0x100, 0x180)} | {chr(c) for c in range(0x218, 0x21c)} | \
            set("ƠơƯư") | {chr(c) for c in range(0x1ea0, 0x1efa)}
PUNCT = set("–—‘’“”„«»‹›…•→←·×№")
BODY = LATIN1 | CYRILLIC | PUNCT
# the alphabet a language's pack adds to the body faces (beyond its catalog texts)
EXT_A = {chr(c) for c in range(0x100, 0x180)}
SCRIPT = {"pl": EXT_A, "tr": EXT_A, "ro": EXT_A | {chr(c) for c in range(0x218, 0x21c)}, "vi": LATIN_EXT - {chr(c) for c in range(0x218, 0x21c)}, "el": GREEK,
          "th": {chr(c) for c in range(0x0E01, 0x0E5C) if unicodedata.category(chr(c)) != "Cn"}}
ALL_CASED = LATIN1 | LATIN_EXT | GREEK | CYRILLIC

# name, pack id, px, weight, built-in base, roles drawn in it, OpenType features
FONTS = [
    ("LXF_S22", 0, 22, 420, BODY, {"text"}, None),
    ("LXF_S22B", 1, 22, 620, BODY, {"text"}, None),
    ("LXF_L28", 2, 28, 420, BODY, {"text", "title"}, None),
    ("LXF_CAPS", 3, 18, 620, ASCII | {"·"}, {"caps"}, None),
    ("LXF_H52", 4, 52, 620, ASCII | set("·…’"), {"title"}, None),
    ("LXF_PIN", 5, 132, 560, set("0123456789 ·-"), set(), ["tnum"]),
]
EXTRA_ROLES = {"ui.cast": {"caps"}}   # also the default CAPS header of a prompt
THAI_MARKS = {0x0E31} | set(range(0x0E34, 0x0E3B)) | set(range(0x0E47, 0x0E4F))


def packed(ch):
    """drawn from the per-language pack, never built in"""
    c = ord(ch)
    return (0x0600 <= c <= 0x06FF or 0xFB50 <= c <= 0xFDFF or 0xFE70 <= c <= 0xFEFF or 0x0E00 <= c <= 0x0E7F or
            0x2E80 <= c <= 0x9FFF or 0xAC00 <= c <= 0xD7AF or 0xF900 <= c <= 0xFAFF or 0xFF00 <= c <= 0xFFEF)


def roles(key):
    parts = key.split(".")
    if parts[0] == "web":
        return set()
    r = {"caps"} if "caps" in parts else {"title"} if "title" in parts else {"text"}
    return r | EXTRA_ROLES.get(key, set())


def upper_pair(ch):
    """the CAPS form of ch when it is one character; Greek capitals drop the accent"""
    up = ch.upper()
    if 0x370 <= ord(ch) <= 0x3ff:
        up = unicodedata.normalize("NFC", "".join(c for c in unicodedata.normalize("NFD", up) if c not in "́̈́"))
    return up if len(up) == 1 and up != ch else None


def upper_text(s, lang):
    """what lxui.c caps() draws for s"""
    out = []
    for ch in s:
        if ch == "i" and lang == "tr":
            out.append("İ")
        else:
            out.append(upper_pair(ch) or ch)
    return "".join(out)


def catalog_chars():
    """{lang: {role: set of characters}} over all catalogs, Arabic as luxi18n.h's LX() returns it"""
    need = {}
    for d in CATALOGS:
        if not os.path.isdir(d):
            continue
        for code, (_, strings) in luxi18n.load(d).items():
            per = need.setdefault(code, {"text": set(), "title": set(), "caps": set()})
            for k, v in strings.items():
                v = luxi18n.visual(v)
                for r in roles(k):
                    s = upper_text(v, code) if r == "caps" else v
                    per[r] |= {c for c in s if ord(c) >= 32}
    return need


def face_for(ch, px, wt, lang):
    if not packed(ch):
        f = ImageFont.truetype(INTER, px * SS)
        f.set_variation_by_axes([max(14, min(32, px)), wt])
        return f
    return luxi18n.face(ord(ch), px * SS, wt, wt >= 600, (lang,) if lang else ())


_inter = {}


def render(px, wt, chars, feat, lang=None):
    """[(cp, left, top, w, h, adv, off)], coverage bytes"""
    glyphs, blob = [], bytearray()
    for ch in chars:
        if packed(ch):
            f = face_for(ch, px, wt, lang)
        else:
            if (px, wt) not in _inter:
                _inter[(px, wt)] = face_for(ch, px, wt, None)
            f = _inter[(px, wt)]
        ff = feat if not packed(ch) else None
        adv = f.getlength(ch, features=ff) / SS
        if ord(ch) in THAI_MARKS:
            adv = 0     # marks sit on the letter before them (as LuxMenu's packs)
        x0, y0, x1, y1 = f.getbbox(ch, anchor="ls", features=ff)
        if x1 <= x0 or y1 <= y0:
            glyphs.append((ord(ch), 0, 0, 0, 0, int(round(adv)), len(blob)))
            continue
        # pad to whole output pixels, keep the pen origin on a pixel boundary
        gx0, gy0 = (x0 // SS) * SS, (y0 // SS) * SS
        gx1, gy1 = -(-x1 // SS) * SS, -(-y1 // SS) * SS
        img = Image.new("L", (gx1 - gx0, gy1 - gy0), 0)
        ImageDraw.Draw(img).text((-gx0, -gy0), ch, font=f, fill=255, anchor="ls", features=ff)
        a = np.asarray(img, np.float32).reshape((gy1 - gy0) // SS, SS, (gx1 - gx0) // SS, SS).mean(axis=(1, 3))
        a = np.clip(np.round(a), 0, 255).astype(np.uint8)
        h, w = a.shape
        glyphs.append((ord(ch), gx0 // SS, -(gy0 // SS), w, h, int(round(adv)), len(blob)))
        blob += a.tobytes()
    return glyphs, bytes(blob)


def metrics(px, wt):
    f = face_for("A", px, wt, None)
    asc, desc = f.getmetrics()
    return int(round(asc / SS)), int(round((asc + desc) / SS))


def width(s, px, wt, lang):
    return sum(face_for(c, px, wt, lang).getlength(c) / SS for c in s if ord(c) not in THAI_MARKS)


def check_widths():
    """warn about catalog titles that need the smaller face, and body lines over two lines"""
    for d in CATALOGS:
        if not os.path.isdir(d):
            continue
        for code, (_, strings) in luxi18n.load(d).items():
            for k, v in strings.items():
                v = luxi18n.visual(v)
                if "title" in roles(k) and width(v, 52, 620, code) > 712:
                    print(f"mkfont: {os.path.basename(os.path.dirname(d))}/{code} {k}: title wider than 712 px at 52 px"
                          f" ({width(v, 52, 620, code):.0f}), drawn at 28 px", file=sys.stderr)


def main():
    if len(sys.argv) not in (2, 3):
        print(__doc__, file=sys.stderr)
        return 2
    need = catalog_chars()
    builtin = {}
    for name, fid, px, wt, base, rl, feat in FONTS:
        s = set(base)
        for r in rl:
            s |= {c for c in need.get("en", {}).get(r, ()) if not packed(c)}
        builtin[name] = s
    pairs = sorted({(ord(c), ord(u)) for c in ALL_CASED for u in [upper_pair(c)] if u})
    out = [f"/* generated by mkfont.py from {INTER} and the catalogs of {', '.join(os.path.basename(os.path.dirname(d)) for d in CATALOGS)}: do not edit */",
           "#ifndef LXFONT_H", "#define LXFONT_H", "#include <stdint.h>",
           "struct lxglyph { uint16_t cp; int16_t left, top; uint16_t w, h, adv; uint32_t off; };",
           "struct lxfont { const struct lxglyph *g; int n; const uint8_t *a; int ascent, line, id; };",
           "/* lower -> upper case for the CAPS headers (lxui.c upper()) */",
           f"static const uint16_t LXF_UPPER[{len(pairs)}][2] = {{"]
    out += ["\t" + " ".join(f"{{ {a}, {b} }}," for a, b in pairs[i:i + 8]) for i in range(0, len(pairs), 8)]
    out.append("};")
    total = 0
    sizes = []
    for name, fid, px, wt, base, rl, feat in FONTS:
        g, blob = render(px, wt, sorted(builtin[name]), feat)
        asc, line = metrics(px, wt)
        total += len(blob)
        sizes.append(f"{name} {len(g)} glyphs {len(blob)} B")
        out.append(f"static const struct lxglyph {name}_g[{len(g)}] = {{")
        out += [f"\t{{ {cp}, {l}, {t}, {w}, {h}, {adv}, {off} }}," for cp, l, t, w, h, adv, off in g]
        out.append("};")
        out.append(f"static const uint8_t {name}_a[{max(1, len(blob))}] = {{")
        for i in range(0, len(blob), 32):
            out.append("\t" + ",".join(str(b) for b in blob[i:i + 32]) + ",")
        out.append("};")
        out.append(f"static const struct lxfont {name} = {{ {name}_g, {len(g)}, {name}_a, {asc}, {line}, {fid} }};")
    out.append("#endif")
    with open(sys.argv[1], "w") as f:
        f.write("\n".join(out) + "\n")
    print(f"mkfont: {len(FONTS)} fonts, {total} bytes of built-in coverage ({'; '.join(sizes)}), {len(pairs)} case pairs",
          file=sys.stderr)
    if len(sys.argv) == 3:
        os.makedirs(sys.argv[2], exist_ok=True)
        for code in sorted(need):
            fonts = []
            for name, fid, px, wt, base, rl, feat in FONTS:
                extra = set(SCRIPT.get(code, ())) if "text" in rl and fid != 1 else set()
                for r in rl:
                    extra |= need[code][r]
                extra = sorted(extra - builtin[name])
                if extra:
                    g, blob = render(px, wt, extra, None, code)
                    fonts.append((fid, g, blob))
            path = os.path.join(sys.argv[2], code + ".lxp")
            if not fonts:
                if os.path.exists(path):
                    os.unlink(path)
                continue
            head = 8 + 20 * len(fonts)
            tables, body, off = [], bytearray(), head
            for fid, g, blob in fonts:     # all glyph arrays first (4-byte aligned), then the coverage
                gb = b"".join(struct.pack("<HhhHHHI", cp, l, t, w, h, adv, o) for cp, l, t, w, h, adv, o in g)
                tables.append([fid, len(g), off, 0, len(blob)])
                body += gb
                off += len(gb)
            for i, (fid, g, blob) in enumerate(fonts):
                tables[i][3] = off
                body += blob
                off += len(blob)
            data = b"LXP1" + struct.pack("<I", len(fonts)) + b"".join(struct.pack("<5I", *t) for t in tables) + bytes(body)
            with open(path, "wb") as f:
                f.write(data)
            print(f"mkfont: {code}.lxp {len(data)} bytes ({', '.join(f'{FONTS[fid][0]} {len(g)}' for fid, g, _ in fonts)})",
                  file=sys.stderr)
    check_widths()
    return 0


if __name__ == "__main__":
    sys.exit(main())
