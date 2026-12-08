#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Translation catalogs of the LuxMIPS programs: check them and list the glyphs a font needs.

Every program with a user interface keeps its texts in <dir>/<code>.lang files, one per language
LuxMenu offers (luxmips/src/luxmenu/lang/*.lang is the list), in LuxMenu's format: UTF-8
"key = value" lines, "#" comments, "@code"/"@rtl" metadata, "\\n" for a line break. At run time
luxmips/src/luxi18n.h reads them from /usr/share/luxmips/lang/<domain>/<code>.lang.

  luxi18n.py langs                  the languages: code, right-to-left flag, native name
  luxi18n.py check DIR...           every language present, the same keys as en.lang, the same
                                    printf conversions in the same order (a translation can never
                                    crash a printf), no empty value; exit 1 on any problem
  luxi18n.py chars DIR...           the code points the catalogs need, as a font sees them (Arabic
                                    already shaped into presentation forms), one hex value a line

As a library (sys.path.insert(0, "luxmips/tools")): languages(), load(dir), check(dir),
codepoints(dirs) -> {cp: set of language codes}, visual(text) (what luxi18n.h's LX() returns for
an Arabic text), face(cp, px, weight=400, bold=False, langs=()) -> a PIL font that has the glyph:
Inter for Latin, Greek, Cyrillic and Vietnamese, Noto Sans Arabic / Thai, Noto Sans CJK with the
regional variant of the languages that use the character (the same choice as luxmenu/mklang.py).
"""
import glob
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
MENU_LANG = os.path.normpath(os.path.join(HERE, "..", "src", "luxmenu", "lang"))

FONT_INTER = "/usr/share/fonts/inter/InterVariable.ttf"
FONT_CJK_REG = "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc"
FONT_CJK_MED = "/usr/share/fonts/noto-cjk/NotoSansCJK-Medium.ttc"
FONT_AR_REG = "/usr/share/fonts/noto/NotoSansArabic-Regular.ttf"
FONT_AR_BLD = "/usr/share/fonts/noto/NotoSansArabic-Bold.ttf"
FONT_TH_REG = "/usr/share/fonts/noto/NotoSansThai-Regular.ttf"
FONT_TH_BLD = "/usr/share/fonts/noto/NotoSansThai-Bold.ttf"

FMT_RE = re.compile(r"%(?:%|[-+#0 ]*\d*(?:\.\d+)?(?:ll|l|z|h|hh)?[diuoxXfFeEgGcsp])")

# Arabic letters U+0621..U+064A: isolated, final, initial, medial (0: none); = luxi18n.h, luxmenu/gfx.c
AR = {
    0x621: (0xFE80, 0, 0, 0),
    0x622: (0xFE81, 0xFE82, 0, 0),
    0x623: (0xFE83, 0xFE84, 0, 0),
    0x624: (0xFE85, 0xFE86, 0, 0),
    0x625: (0xFE87, 0xFE88, 0, 0),
    0x626: (0xFE89, 0xFE8A, 0xFE8B, 0xFE8C),
    0x627: (0xFE8D, 0xFE8E, 0, 0),
    0x628: (0xFE8F, 0xFE90, 0xFE91, 0xFE92),
    0x629: (0xFE93, 0xFE94, 0, 0),
    0x62A: (0xFE95, 0xFE96, 0xFE97, 0xFE98),
    0x62B: (0xFE99, 0xFE9A, 0xFE9B, 0xFE9C),
    0x62C: (0xFE9D, 0xFE9E, 0xFE9F, 0xFEA0),
    0x62D: (0xFEA1, 0xFEA2, 0xFEA3, 0xFEA4),
    0x62E: (0xFEA5, 0xFEA6, 0xFEA7, 0xFEA8),
    0x62F: (0xFEA9, 0xFEAA, 0, 0),
    0x630: (0xFEAB, 0xFEAC, 0, 0),
    0x631: (0xFEAD, 0xFEAE, 0, 0),
    0x632: (0xFEAF, 0xFEB0, 0, 0),
    0x633: (0xFEB1, 0xFEB2, 0xFEB3, 0xFEB4),
    0x634: (0xFEB5, 0xFEB6, 0xFEB7, 0xFEB8),
    0x635: (0xFEB9, 0xFEBA, 0xFEBB, 0xFEBC),
    0x636: (0xFEBD, 0xFEBE, 0xFEBF, 0xFEC0),
    0x637: (0xFEC1, 0xFEC2, 0xFEC3, 0xFEC4),
    0x638: (0xFEC5, 0xFEC6, 0xFEC7, 0xFEC8),
    0x639: (0xFEC9, 0xFECA, 0xFECB, 0xFECC),
    0x63A: (0xFECD, 0xFECE, 0xFECF, 0xFED0),
    0x640: (0x640, 0x640, 0x640, 0x640),
    0x641: (0xFED1, 0xFED2, 0xFED3, 0xFED4),
    0x642: (0xFED5, 0xFED6, 0xFED7, 0xFED8),
    0x643: (0xFED9, 0xFEDA, 0xFEDB, 0xFEDC),
    0x644: (0xFEDD, 0xFEDE, 0xFEDF, 0xFEE0),
    0x645: (0xFEE1, 0xFEE2, 0xFEE3, 0xFEE4),
    0x646: (0xFEE5, 0xFEE6, 0xFEE7, 0xFEE8),
    0x647: (0xFEE9, 0xFEEA, 0xFEEB, 0xFEEC),
    0x648: (0xFEED, 0xFEEE, 0, 0),
    0x649: (0xFEEF, 0xFEF0, 0, 0),
    0x64A: (0xFEF1, 0xFEF2, 0xFEF3, 0xFEF4),
}


def parse(path):
    meta, strings = {}, {}
    with open(path, encoding="utf-8-sig") as f:
        for ln, raw in enumerate(f, 1):
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            if "=" not in line:
                raise ValueError("%s:%d: no '='" % (path, ln))
            k, v = (x.strip() for x in line.split("=", 1))
            v = v.replace("\\n", "\n").replace("\\t", "\t")
            (meta if k.startswith("@") else strings)[k.lstrip("@")] = v
    return meta, strings


def languages():
    """[(code, rtl, name)] in LuxMenu's picker order"""
    out = []
    for p in glob.glob(os.path.join(MENU_LANG, "*.lang")):
        meta, _ = parse(p)
        out.append((int(meta.get("order", 999)), meta["code"], meta.get("rtl", "0") == "1", meta.get("name", "")))
    return [(c, r, n) for _, c, r, n in sorted(out)]


def load(d):
    """{code: (meta, strings)} for the .lang files in d"""
    return {os.path.basename(p)[:-5]: parse(p) for p in sorted(glob.glob(os.path.join(d, "*.lang")))}


def fmt_sig(s):
    return [m.group(0) for m in FMT_RE.finditer(s) if m.group(0) != "%%"]


def check(d):
    """problems found in d (an empty list when the catalogs are fine)"""
    probs = []
    cats = load(d)
    if "en" not in cats:
        return ["%s: no en.lang" % d]
    en = cats["en"][1]
    for code, rtl, _ in languages():
        if code not in cats:
            probs.append("%s: %s.lang missing" % (d, code))
            continue
        meta, s = cats[code]
        if meta.get("code", code) != code:
            probs.append("%s/%s.lang: @code = %s" % (d, code, meta.get("code")))
        if (meta.get("rtl", "0") == "1") != rtl:
            probs.append("%s/%s.lang: @rtl must be %d" % (d, code, rtl))
        for k in sorted(set(en) - set(s)):
            probs.append("%s/%s.lang: missing %s" % (d, code, k))
        for k in sorted(set(s) - set(en)):
            probs.append("%s/%s.lang: unknown key %s" % (d, code, k))
        for k in sorted(set(s) & set(en)):
            if not s[k].strip():
                probs.append("%s/%s.lang: %s is empty" % (d, code, k))
            if fmt_sig(s[k]) != fmt_sig(en[k]):
                probs.append("%s/%s.lang: %s has %s, English has %s" % (d, code, k, fmt_sig(s[k]), fmt_sig(en[k])))
    for code in sorted(set(cats) - {c for c, _, _ in languages()}):
        probs.append("%s/%s.lang: not a LuxMenu language" % (d, code))
    return probs


CONV_RE = re.compile(r"%(?:%|[-+# 0]*\d*(?:\.\d+)?[lhz]*[diuoxXfFeEgGcsp])")
CONV, PCT, NCONV = 0xE000, 0xE0FF, 16


def visual(text):
    """the Arabic text shaped and in visual order, exactly as luxi18n.h makes it: the same steps as
    luxmenu gfx.c, with printf conversions kept whole and made positional ("%2$d")"""
    if not any(0x600 <= ord(c) <= 0x6FF for c in text):
        return text
    cps, specs, pos = [], [None], 0
    for m in CONV_RE.finditer(text):
        cps += [ord(c) for c in text[pos:m.start()]]
        if m.group(0) == "%%":
            cps.append(PCT)
        elif len(specs) <= NCONV:
            specs.append(m.group(0)[1:])
            cps.append(CONV + len(specs) - 1)
        else:
            cps += [ord(c) for c in m.group(0)]
        pos = m.end()
    cps += [ord(c) for c in text[pos:]]
    joins_next = lambda c: c in AR and AR[c][2] != 0
    joins_prev = lambda c: c in AR and AR[c][1] != 0
    sh, i, n = [], 0, len(cps)
    while i < n:
        c = cps[i]
        prev_j = i > 0 and joins_next(cps[i - 1])
        if c == 0x644 and i + 1 < n:
            lig = {0x622: (0xFEF5, 0xFEF6), 0x623: (0xFEF7, 0xFEF8), 0x625: (0xFEF9, 0xFEFA),
                   0x627: (0xFEFB, 0xFEFC)}.get(cps[i + 1])
            if lig:
                sh.append(lig[1] if prev_j else lig[0])
                i += 2
                continue
        if c in AR and AR[c][0]:
            iso, fin, ini, med = AR[c]
            next_j = i + 1 < n and joins_prev(cps[i + 1])
            c = med if prev_j and next_j and med else fin if prev_j and fin else ini if next_j and ini else iso
        else:
            c = {ord("("): ord(")"), ord(")"): ord("("), ord("["): ord("]"), ord("]"): ord("[")}.get(c, c)
        sh.append(c)
        i += 1
    out = sh[::-1]
    atom = lambda c: (c < 128 and chr(c).isalnum()) or CONV < c <= CONV + NCONV
    pct = lambda c: c in (ord("%"), PCT)
    glue = lambda c: chr(c) in ".:/-_+@" or pct(c)
    i, m = 0, len(out)
    while i < m:
        if not atom(out[i]):
            i += 1
            continue
        a = b = i
        while b + 1 < m:
            if atom(out[b + 1]):
                b += 1
            elif (glue(out[b + 1]) or out[b + 1] == 32) and b + 2 < m and atom(out[b + 2]):
                b += 2
            elif pct(out[b + 1]) and atom(out[b]):
                b += 1
            else:
                break
        out[a:b + 1] = out[a:b + 1][::-1]
        i = b + 1
    res = []
    for c in out:
        if c == PCT:
            res.append("%%")
        elif CONV < c <= CONV + NCONV:
            res.append("%%%d$%s" % (c - CONV, specs[c - CONV]))
        else:
            res.append(chr(c))
    return "".join(res)


def visual_menu(text):
    """what luxmenu gfx.c draws for an already formatted text (no conversions left)"""
    return visual(text.replace("%", "%%")).replace("%%", "%")


def codepoints(dirs):
    """{code point: set of language codes} over every value of the catalogs in dirs"""
    need = {}
    for d in dirs:
        for code, (_, s) in load(d).items():
            for v in s.values():
                for ch in visual(v):
                    if ord(ch) >= 32:
                        need.setdefault(ord(ch), set()).add(code)
    return need


_faces = {}


def face(cp, px, weight=400, bold=False, langs=()):
    """a PIL ImageFont (px pixels) that draws cp in the style LuxMenu uses for its script"""
    from PIL import ImageFont
    if 0x600 <= cp <= 0x6FF or 0xFE70 <= cp <= 0xFEFF:
        key = (FONT_AR_BLD if bold else FONT_AR_REG, 0, px)
    elif 0xE00 <= cp <= 0xE7F:
        key = (FONT_TH_BLD if bold else FONT_TH_REG, 0, px)
    elif 0x3000 <= cp <= 0x9FFF or 0xAC00 <= cp <= 0xD7AF or 0xF900 <= cp <= 0xFAFF or 0xFF00 <= cp <= 0xFFEF:
        langs = set(langs)
        if 0xAC00 <= cp <= 0xD7AF or langs == {"ko"}:
            idx = 1
        elif "ja" in langs:
            idx = 0
        elif "zh-TW" in langs and "zh-CN" not in langs:
            idx = 3
        elif "zh-CN" in langs:
            idx = 2
        else:
            idx = 0
        key = (FONT_CJK_MED if bold else FONT_CJK_REG, idx, px)
    else:
        key = (FONT_INTER, weight, px)
    if key not in _faces:
        if key[0] == FONT_INTER:
            f = ImageFont.truetype(FONT_INTER, px)
            f.set_variation_by_axes([max(14, min(32, px)), weight])
        else:
            f = ImageFont.truetype(key[0], px, index=key[1], layout_engine=ImageFont.Layout.BASIC)
        _faces[key] = f
    return _faces[key]


def main(argv):
    if len(argv) >= 1 and argv[0] == "langs":
        for code, rtl, name in languages():
            print("%-6s %d %s" % (code, rtl, name))
        return 0
    if len(argv) >= 2 and argv[0] == "check":
        probs = [p for d in argv[1:] for p in check(d)]
        for p in probs:
            print(p)
        if not probs:
            print("ok: %s (%d languages)" % (" ".join(argv[1:]), len(languages())))
        return 1 if probs else 0
    if len(argv) >= 2 and argv[0] == "chars":
        for cp in sorted(codepoints(argv[1:])):
            print("%04X" % cp)
        return 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
