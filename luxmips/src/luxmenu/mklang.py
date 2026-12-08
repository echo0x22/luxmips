#!/usr/bin/env python3
"""LuxMenu i18n validator & per-language glyph pack (.lxf) compiler.

Reads all lang/*.lang files:
  1. Validates every .lang file against lang/en.lang (keys, @metadata, and exact
     printf format specifier compatibility so no community translation can crash).
  2. Computes all codepoints outside luxmenu.dat's base Inter/Mono charset, from the
     catalog and from the Name[<code>]= / Comment[<code>]= lines of every .app entry in the
     tree (the Apps screen and the Games hub draw them in the current language's fonts).
  3. Applies the EXACT same Arabic contextual shaping (Presentation Forms-B +
     Lam-Alef ligatures) as gfx.c so every Arabic shaped glyph is rasterized.
  4. Packs compact LZ4-compressed LMD2 FONT overlays:
       lang/<code>.lxf   (only when a language needs glyphs outside base charset)
       lang/_names.lxf   (all native @name endonyms for the Language Picker)

Usage:
  python3 mklang.py              # validate all + build all .lxf packs
  python3 mklang.py --check      # validate only (fast, no font rasterization)
"""
import argparse
import glob
import os
import re
import struct
import sys
import numpy as np
from PIL import Image, ImageDraw, ImageFont
import lz4.block

HERE = os.path.dirname(os.path.abspath(__file__))
LANG_DIR = os.path.join(HERE, "lang")
SS = 3

# Base charset already inside luxmenu.dat (kept in sync with mkassets.py)
BASE_ASCII = set(range(0x20, 0x7F))
BASE_LATIN1 = set(range(0xA0, 0x100))
BASE_CYR = set(range(0x400, 0x460))
BASE_EXTRA = {
    0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2026,
    0x2039, 0x203A, 0x2116, 0x2190, 0x2192, 0x2212, 0x2022,
}
BASE_CHARSET = BASE_ASCII | BASE_LATIN1 | BASE_CYR | BASE_EXTRA

# UI fonts that render translated text (clock c92/c196 are digits only)
UI_FONTS = [
    ("i18sb", 18, 620, True),
    ("i22",   22, 420, False),
    ("i22sb", 22, 620, True),
    ("i24",   24, 420, False),
    ("i24sb", 24, 620, True),
    ("i28",   28, 420, False),
    ("i28sb", 28, 620, True),
    ("i36",   36, 420, False),
    ("i36sb", 36, 620, True),
    ("i52sb", 52, 620, True),
    ("m22",   22, 420, False),
    ("m24",   24, 420, False),
]

NAME_FONTS = [
    ("i18sb", 18, 620, True),
    ("i22",   22, 420, False),
    ("i24",   24, 420, False),
    ("i24sb", 24, 620, True),
    ("i28",   28, 420, False),
    ("i28sb", 28, 620, True),
]

# Font notice: what this writes embeds glyphs of the fonts below; a binary or image built from it carries licenses/ (FONTS.md).
FONT_INTER = "/usr/share/fonts/inter/InterVariable.ttf"
FONT_CJK_REG = "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc"
FONT_CJK_MED = "/usr/share/fonts/noto-cjk/NotoSansCJK-Medium.ttc"
FONT_AR_REG = "/usr/share/fonts/noto/NotoSansArabic-Regular.ttf"
FONT_AR_BLD = "/usr/share/fonts/noto/NotoSansArabic-Bold.ttf"
FONT_TH_REG = "/usr/share/fonts/noto/NotoSansThai-Regular.ttf"
FONT_TH_BLD = "/usr/share/fonts/noto/NotoSansThai-Bold.ttf"
FONT_NOTO_REG = "/usr/share/fonts/noto/NotoSans-Regular.ttf"
FONT_NOTO_BLD = "/usr/share/fonts/noto/NotoSans-Bold.ttf"

# Exact mirror of gfx.c Arabic Presentation Forms-B table
AR_TBL = {
    0x0621: (0xFE80, 0,      0,      0),
    0x0622: (0xFE81, 0xFE82, 0,      0),
    0x0623: (0xFE83, 0xFE84, 0,      0),
    0x0624: (0xFE85, 0xFE86, 0,      0),
    0x0625: (0xFE87, 0xFE88, 0,      0),
    0x0626: (0xFE89, 0xFE8A, 0xFE8B, 0xFE8C),
    0x0627: (0xFE8D, 0xFE8E, 0,      0),
    0x0628: (0xFE8F, 0xFE90, 0xFE91, 0xFE92),
    0x0629: (0xFE93, 0xFE94, 0,      0),
    0x062A: (0xFE95, 0xFE96, 0xFE97, 0xFE98),
    0x062B: (0xFE99, 0xFE9A, 0xFE9B, 0xFE9C),
    0x062C: (0xFE9D, 0xFE9E, 0xFE9F, 0xFEA0),
    0x062D: (0xFEA1, 0xFEA2, 0xFEA3, 0xFEA4),
    0x062E: (0xFEA5, 0xFEA6, 0xFEA7, 0xFEA8),
    0x062F: (0xFEA9, 0xFEAA, 0,      0),
    0x0630: (0xFEAB, 0xFEAC, 0,      0),
    0x0631: (0xFEAD, 0xFEAE, 0,      0),
    0x0632: (0xFEAF, 0xFEB0, 0,      0),
    0x0633: (0xFEB1, 0xFEB2, 0xFEB3, 0xFEB4),
    0x0634: (0xFEB5, 0xFEB6, 0xFEB7, 0xFEB8),
    0x0635: (0xFEB9, 0xFEBA, 0xFEBB, 0xFEBC),
    0x0636: (0xFEBD, 0xFEBE, 0xFEBF, 0xFEC0),
    0x0637: (0xFEC1, 0xFEC2, 0xFEC3, 0xFEC4),
    0x0638: (0xFEC5, 0xFEC6, 0xFEC7, 0xFEC8),
    0x0639: (0xFEC9, 0xFECA, 0xFECB, 0xFECC),
    0x063A: (0xFECD, 0xFECE, 0xFECF, 0xFED0),
    0x0640: (0x0640, 0x0640, 0x0640, 0x0640),
    0x0641: (0xFED1, 0xFED2, 0xFED3, 0xFED4),
    0x0642: (0xFED5, 0xFED6, 0xFED7, 0xFED8),
    0x0643: (0xFED9, 0xFEDA, 0xFEDB, 0xFEDC),
    0x0644: (0xFEDD, 0xFEDE, 0xFEDF, 0xFEE0),
    0x0645: (0xFEE1, 0xFEE2, 0xFEE3, 0xFEE4),
    0x0646: (0xFEE5, 0xFEE6, 0xFEE7, 0xFEE8),
    0x0647: (0xFEE9, 0xFEEA, 0xFEEB, 0xFEEC),
    0x0648: (0xFEED, 0xFEEE, 0,      0),
    0x0649: (0xFEEF, 0xFEF0, 0,      0),
    0x064A: (0xFEF1, 0xFEF2, 0xFEF3, 0xFEF4),
}


def shape_arabic_cps(text):
    """Return all codepoints gfx.c will request for an Arabic-containing string."""
    in_cps = [ord(ch) for ch in text]
    out = []
    n = len(in_cps)
    i = 0
    while i < n:
        c = in_cps[i]
        prev_j = i > 0 and in_cps[i - 1] in AR_TBL and AR_TBL[in_cps[i - 1]][2] != 0
        if c == 0x0644 and i + 1 < n:
            nx = in_cps[i + 1]
            lig = {
                0x0622: 0xFEF6 if prev_j else 0xFEF5,
                0x0623: 0xFEF8 if prev_j else 0xFEF7,
                0x0625: 0xFEFA if prev_j else 0xFEF9,
                0x0627: 0xFEFC if prev_j else 0xFEFB,
            }.get(nx, 0)
            if lig:
                out.append(lig)
                i += 2
                continue
        if c in AR_TBL:
            iso, fin, ini, med = AR_TBL[c]
            next_j = i + 1 < n and in_cps[i + 1] in AR_TBL and AR_TBL[in_cps[i + 1]][1] != 0
            if prev_j and next_j and med:
                out.append(med)
            elif prev_j and fin:
                out.append(fin)
            elif next_j and ini:
                out.append(ini)
            else:
                out.append(iso)
        else:
            out.append(c)
        i += 1
    return out


def to_upper_cp(cp):
    if 0x61 <= cp <= 0x7A:
        return cp - 32
    if (0xE0 <= cp <= 0xF6) or (0xF8 <= cp <= 0xFE):
        return cp - 32
    if cp == 0x3C2:  # Greek final sigma
        return 0x3A3
    if 0x3B1 <= cp <= 0x3C9:
        return cp - 32
    greek_tonos = {0x3AC: 0x391, 0x3AD: 0x395, 0x3AE: 0x397, 0x3AF: 0x399, 0x3CC: 0x39F, 0x3CD: 0x3A5,
                   0x3CE: 0x3A9, 0x3CA: 0x3AA, 0x390: 0x3AA, 0x3CB: 0x3AB, 0x3B0: 0x3AB}  # = gfx.c
    if cp in greek_tonos:
        return greek_tonos[cp]
    if 0x430 <= cp <= 0x44F:
        return cp - 32
    if 0x450 <= cp <= 0x45F:
        return cp - 80
    if cp == 0x491:
        return 0x490
    return cp


def parse_lang(path):
    meta = {}
    strings = {}
    with open(path, "r", encoding="utf-8-sig") as f:
        for ln, raw in enumerate(f, 1):
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            if "=" not in line:
                raise ValueError(f"{path}:{ln}: missing '='")
            k, v = line.split("=", 1)
            k, v = k.strip(), v.strip()
            v = v.replace("\\n", "\n").replace("\\t", "\t")
            if k.startswith("@"):
                meta[k[1:]] = v
            else:
                strings[k] = v
    return meta, strings


FMT_RE = re.compile(r"%(?:%|[-+#0 ]*\d*(?:\.\d+)?(?:ll|l|z)?[diuoxXfFeEgGcsp])")


def fmt_sig(s):
    return [m.group(0) for m in FMT_RE.finditer(s) if m.group(0) != "%%"]


_font_cache = {}


def get_face(code, cp, size, wt, bold):
    px = int(round(size * SS))
    # Choose the cleanest native font for each script
    if (0x0600 <= cp <= 0x06FF) or (0xFE70 <= cp <= 0xFEFF):
        path = FONT_AR_BLD if bold else FONT_AR_REG
        key = (path, 0, px)
    elif 0x0E00 <= cp <= 0x0E7F:
        path = FONT_TH_BLD if bold else FONT_TH_REG
        key = (path, 0, px)
    elif (0x3000 <= cp <= 0x9FFF) or (0xAC00 <= cp <= 0xD7AF) or (0xF900 <= cp <= 0xFAFF) or (0xFF00 <= cp <= 0xFFEF):
        # CJK: match TTC face index to exact regional orthography
        idx = {"ja": 0, "ko": 1, "zh-CN": 2, "zh-TW": 3}.get(code, 0)
        if code == "_names":
            if 0xAC00 <= cp <= 0xD7AF:
                idx = 1
            elif cp in (ord("繁"), ord("體")):
                idx = 3
            elif cp in (ord("简"), ord("体"), ord("中"), ord("文")):
                idx = 2
            else:
                idx = 0
        path = FONT_CJK_MED if bold else FONT_CJK_REG
        key = (path, idx, px)
    else:
        key = (FONT_INTER, wt, px)

    if key not in _font_cache:
        if key[0] == FONT_INTER:
            f = ImageFont.truetype(FONT_INTER, px)
            f.set_variation_by_axes([max(14, min(32, size)), wt])
        else:
            f = ImageFont.truetype(key[0], px, index=key[1], layout_engine=ImageFont.Layout.BASIC)
        _font_cache[key] = f
    return _font_cache[key]


def glyph_bitmap(f3, s):
    l, t, r, b = f3.getbbox(s, anchor="ls")
    if r <= l or b <= t:
        return None
    L, T = (l // SS) * SS - SS, (t // SS) * SS - SS
    R, B = -(-r // SS) * SS + SS, -(-b // SS) * SS + SS
    img = Image.new("L", (R - L, B - T), 0)
    ImageDraw.Draw(img).text((-L, -T), s, font=f3, fill=255, anchor="ls")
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


def pack_lxf(out_path, code, cps, font_specs):
    cps = sorted(cps)
    if not cps:
        if os.path.exists(out_path):
            os.unlink(out_path)
        return 0
    blocks = []
    for name, size, wt, bold in font_specs:
        entries, bitmaps, off = [], [], 0
        ref_f = get_face(code, cps[0], size, wt, bold)
        asc, desc = [v / SS for v in ref_f.getmetrics()]
        for cp in cps:
            f3 = get_face(code, cp, size, wt, bold)
            s = chr(cp)
            adv = f3.getlength(s) / SS
            # Thai combining vowel/tone marks must have 0 advance so they stack cleanly
            if (0x0E31 == cp) or (0x0E34 <= cp <= 0x0E3A) or (0x0E47 <= cp <= 0x0E4E):
                adv = 0.0
            g = glyph_bitmap(f3, s)
            if g is None:
                entries.append((cp, adv, 0, 0, 0, 0, 0.0, 0.0, 0))
                continue
            a, bx, by, inkl, inkr = g
            entries.append((cp, adv, bx, by, a.shape[1], a.shape[0], inkl, inkr, off))
            bitmaps.append(a.tobytes())
            off += a.size
        entries.sort()
        out = bytearray(struct.pack("<HHHHHH", size, int(round(asc)), int(round(desc)), len(entries), 0, 0))
        for cp, adv, bx, by, w, h, inkl, inkr, o in entries:
            out += struct.pack("<IihhHHiiI", cp, int(round(adv * 64)), bx, by, w, h,
                               int(round(inkl * 64)), int(round(inkr * 64)), o)
        out += b"".join(bitmaps)
        raw = bytes(out)
        stored, flags = raw, 0
        if len(raw) > 64:
            comp = lz4.block.compress(raw, mode="high_compression", compression=12, store_size=False)
            if len(comp) < len(raw):
                stored, flags = comp, 1
        nm = name.encode()[:23].ljust(24, b"\0")
        blocks.append((b"FONT" + nm, len(raw), flags, stored))

    # Write LMD2 container (exact format expected by assets.c & i18n.c)
    hdr_size = 8 + len(blocks) * 44
    off = hdr_size
    index = bytearray(struct.pack("<4sI", b"LMD2", len(blocks)))
    body = bytearray()
    for head, raw_n, flags, stored in blocks:
        index += head + struct.pack("<IIII", off, raw_n, len(stored), flags)
        body += stored
        off += len(stored)
    with open(out_path, "wb") as f:
        f.write(index)
        f.write(body)
    return len(index) + len(body)


# .app entries the menu shows (installed to /usr/share/luxmips/apps/): their translated names
APP_GLOBS = [
    os.path.join(HERE, "..", "*", "*.app"),
    os.path.join(HERE, "..", "*", "*", "*.app"),
    os.path.join(HERE, "..", "..", "distro", "profile", "usr", "share", "luxmips", "apps", "*.app"),
]
APP_KEY_RE = re.compile(r"^(?:Name|Comment)\[([A-Za-z_-]+)\]=(.*)$")


def app_texts():
    """{language code: [Name/Comment texts]} from every .app file in the tree."""
    out = {}
    seen = set()
    for pattern in APP_GLOBS:
        for path in sorted(glob.glob(pattern)):
            real = os.path.realpath(path)
            if real in seen or "/build/" in real:
                continue
            seen.add(real)
            with open(path, "r", encoding="utf-8", errors="replace") as f:
                for line in f:
                    m = APP_KEY_RE.match(line.rstrip("\r\n"))
                    if m:
                        out.setdefault(m.group(1).replace("_", "-"), []).append(m.group(2))
    return out


def collect_extra_cps(texts):
    extra = set()
    for s in texts:
        has_ar = any(0x0600 <= ord(c) <= 0x06FF for c in s)
        cps = shape_arabic_cps(s) if has_ar else [ord(c) for c in s]
        for cp in cps:
            if cp < 0x20:
                continue
            if cp not in BASE_CHARSET:
                extra.add(cp)
            up = to_upper_cp(cp)
            if up not in BASE_CHARSET:
                extra.add(up)
    return extra


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true", help="validate .lang files only")
    args = ap.parse_args()

    en_path = os.path.join(LANG_DIR, "en.lang")
    en_meta, en_str = parse_lang(en_path)
    en_sigs = {k: fmt_sig(v) for k, v in en_str.items()}
    print(f"master en.lang: {len(en_str)} keys")

    files = sorted(glob.glob(os.path.join(LANG_DIR, "*.lang")))
    apps = app_texts()
    all_names = []
    errors = 0
    total_lxf = 0

    for path in files:
        meta, strings = parse_lang(path)
        code = meta.get("code", "")
        name = meta.get("name", "")
        if not code or not name:
            print(f"ERROR: {path} missing @code or @name")
            errors += 1
            continue
        all_names.append(name)
        missing = [k for k in en_str if k not in strings]
        extra_k = [k for k in strings if k not in en_str]
        bad_fmt = []
        for k, v in strings.items():
            if k in en_sigs and fmt_sig(v) != en_sigs[k]:
                bad_fmt.append((k, en_sigs[k], fmt_sig(v)))
            elif en_sigs.get(k) and "%" in FMT_RE.sub("", v):
                # a format string: no stray % and no conversion FMT_RE does not know (%n, %*d)
                bad_fmt.append((k, en_sigs[k], v))
        if missing or extra_k or bad_fmt:
            print(f"FAIL {code} ({path}): missing={len(missing)} extra={len(extra_k)} bad_fmt={len(bad_fmt)}")
            if missing:
                print("  missing:", missing[:10])
            if extra_k:
                print("  extra:", extra_k[:10])
            if bad_fmt:
                print("  bad_fmt:", bad_fmt[:5])
            errors += 1
            continue

        extra_cps = collect_extra_cps(list(strings.values()) + [name] + apps.get(code, []))
        lxf_path = os.path.join(LANG_DIR, f"{code}.lxf")
        if args.check:
            print(f"ok   {code:<6s} {name:<18s} {len(strings):3d} keys, {len(extra_cps):4d} extra glyphs")
        else:
            sz = pack_lxf(lxf_path, code, extra_cps, UI_FONTS)
            total_lxf += sz
            print(f"ok   {code:<6s} {name:<18s} {len(strings):3d} keys, {len(extra_cps):4d} extra glyphs, lxf={sz:6d} B")

    if errors:
        sys.exit(1)

    name_cps = collect_extra_cps(all_names)
    if not args.check:
        nsz = pack_lxf(os.path.join(LANG_DIR, "_names.lxf"), "_names", name_cps, NAME_FONTS)
        total_lxf += nsz
        print(f"ok   _names.lxf: {len(all_names)} languages, {len(name_cps)} glyphs, {nsz} B")
        print(f"total .lxf packs: {total_lxf / 1024:.1f} KiB across {len(files)} languages")


if __name__ == "__main__":
    main()
