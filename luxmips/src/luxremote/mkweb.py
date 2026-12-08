#!/usr/bin/env python3
"""luxremote: build web.h, the page and its files compiled into the server.

  web/index.html            the page (CSS and JS inline; nothing is loaded from the Internet)
  manifest.webmanifest      installable as a home-screen app
  icon-192/512.png, apple-touch-icon.png, icon.svg   drawn here: the lens and the spectrum
  inter.woff2               Inter (SIL OFL), weights 400-650, Latin (with Vietnamese), Greek, Cyrillic
  web/lang/<code>.lang      the page's words in every LuxMenu language, put into the page as the table T
  lang/<code>.lang          the code screen's words (pre-rendered here, one line per language: captions)

Text files are stored twice, plain and gzip (-9), and served gzip to every phone.
Needs Pillow and numpy; fontTools + brotli for the font (without them the page falls back to system fonts).
"""
import gzip, io, json, math, os, re, subprocess, sys, tempfile
import numpy as np
from PIL import Image, ImageDraw, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools"))
import luxi18n                                            # noqa: E402
# Font notice: what this writes embeds glyphs of the fonts below; a binary or image built from it carries licenses/ (FONTS.md).
INTER = "/usr/share/fonts/inter/InterVariable.ttf"

BG = (12, 14, 16)
LUX = (255, 214, 150)
BEAM = (255, 244, 228)
SPECTRUM = [(255, 96, 84), (255, 190, 92), (120, 228, 160), (96, 170, 255), (172, 124, 255)]


def icon(size, maskable=False):
    """The splash's picture: a beam enters a lens and leaves as the five destination rays."""
    S = 4 * size
    im = Image.new("RGB", (S, S), BG)
    glow = Image.new("RGB", (S, S), (0, 0, 0))
    g = ImageDraw.Draw(glow)
    d = ImageDraw.Draw(im)
    pad = 0.16 if maskable else 0.06
    cx, cy, r = S * 0.43, S * 0.5, S * (0.5 - pad) * 0.42
    w = max(2, int(S * 0.018))
    # rays: from the lens to the right edge, fanned
    for i, col in enumerate(SPECTRUM):
        a = math.radians(-24 + 12 * i)
        x1 = S * (1 - pad * 0.6)
        y1 = cy + math.tan(a) * (x1 - cx)
        g.line([(cx + r * 0.9, cy), (x1, y1)], fill=tuple(int(c * 0.55) for c in col), width=w * 5)
        d.line([(cx + r * 0.9, cy), (x1, y1)], fill=col, width=w)
    # beam from the left
    x0 = S * pad * 0.6
    g.line([(x0, cy), (cx - r, cy)], fill=(120, 110, 96), width=w * 6)
    d.line([(x0, cy), (cx - r, cy)], fill=BEAM, width=int(w * 1.2))
    # lens: a soft disc and a ring
    g.ellipse([cx - r * 1.25, cy - r * 1.25, cx + r * 1.25, cy + r * 1.25], fill=(70, 52, 30))
    d.ellipse([cx - r, cy - r, cx + r, cy + r], fill=(22, 20, 18), outline=LUX, width=int(w * 1.6))
    d.ellipse([cx - r * 0.42, cy - r * 0.42, cx + r * 0.42, cy + r * 0.42], outline=(245, 166, 60), width=w)
    glow = glow.filter(ImageFilter.GaussianBlur(S * 0.03))
    im = Image.fromarray(np.clip(np.asarray(im, dtype=int) + np.asarray(glow, dtype=int), 0, 255).astype("uint8"))
    return im.resize((size, size), Image.LANCZOS)


def png(im):
    b = io.BytesIO()
    im.quantize(colors=96, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.FLOYDSTEINBERG).save(b, "PNG", optimize=True)
    return b.getvalue()


SVG = """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64"><rect width="64" height="64" rx="14" fill="#0c0e10"/>
<g stroke-width="2" stroke-linecap="round"><path d="M4 32h14" stroke="#fff4e4"/>
<path d="M33 32 62 19" stroke="#ff6054"/><path d="M33 32 62 25.5" stroke="#ffbe5c"/><path d="M33 32h29" stroke="#78e4a0"/>
<path d="M33 32 62 38.5" stroke="#60aaff"/><path d="M33 32 62 45" stroke="#ac7cff"/></g>
<circle cx="27" cy="32" r="10" fill="#161412" stroke="#ffd696" stroke-width="2.6"/><circle cx="27" cy="32" r="4" fill="none" stroke="#f5a63c" stroke-width="1.6"/></svg>
"""


SIZES = (96, 144, 192, 256, 384, 512)
# only registered where the browser treats the page as secure (see the page): network first,
# nothing cached, so the remote never shows stale state
SW = """self.addEventListener("install", e => self.skipWaiting());
self.addEventListener("activate", e => e.waitUntil(self.clients.claim()));
self.addEventListener("fetch", e => e.respondWith(fetch(e.request)));
"""


def font(extra=()):
    """Inter for the page: ASCII, Latin-1, Cyrillic, punctuation and arrows, and every other letter
    the page's word tables use (Latin with diacritics, Greek, Vietnamese; pyftsubset drops the
    ones Inter does not have: Arabic, Thai and CJK come from the phone's own fonts)"""
    uni = "U+0020-007E,U+00A0-00FF,U+0400-045F,U+2010-2027,U+2030-203A,U+2190-2193,U+2212,U+2116,U+2318,U+23CE,U+21E5,U+232B"
    uni += "".join(",U+%04X" % cp for cp in sorted(extra))
    try:
        with tempfile.TemporaryDirectory() as t:
            inst, out = os.path.join(t, "i.ttf"), os.path.join(t, "o.woff2")
            # a fixed "modified" date in the font: the same web.h from the same sources
            env = dict(os.environ, SOURCE_DATE_EPOCH="0")
            subprocess.run(["fonttools", "varLib.instancer", INTER, "wght=400:650", "opsz=14", "-o", inst],
                           check=True, capture_output=True, env=env)
            subprocess.run(["pyftsubset", inst, "--unicodes=" + uni,
                            "--layout-features=kern,liga,calt,tnum,case", "--flavor=woff2",
                            "--output-file=" + out], check=True, capture_output=True, env=env)
            return open(out, "rb").read()
    except Exception as e:
        print("mkweb: no font (%s); the page uses system fonts" % e, file=sys.stderr)
        return None


def page_words():
    """T (the page's word tables, {code: {key: text or [items]}}) and LANGS ([code, native name]) from web/lang"""
    tables = {}
    for code, (_, s) in luxi18n.load(os.path.join(HERE, "web", "lang")).items():
        tab = {}
        for k, v in s.items():
            m = re.match(r"^(.*)\.(\d+)$", k)
            if m:
                tab.setdefault(m.group(1), []).append((int(m.group(2)), v))
            else:
                tab[k] = v
        tables[code] = {k: [x for _, x in sorted(v)] if isinstance(v, list) else v for k, v in tab.items()}
    langs = [[c, n] for c, _, n in luxi18n.languages() if c in tables]
    return tables, langs


def inter(size, wght):
    from PIL import ImageFont
    f = ImageFont.truetype(INTER, size)
    try:
        f.set_variation_by_axes([14, wght])
    except Exception:
        pass
    return f


def line_mask(text, size, wght, code):
    """One line of the code screen's words, 8-bit coverage. Latin, Greek and Cyrillic in Inter (one
    run: drawn exactly as before), Arabic, Thai and CJK in the face luxi18n picks for the language;
    Arabic in visual order (presentation forms, left to right), as luxi18n.h gives it."""
    text = luxi18n.visual(text)
    f_inter = inter(size, wght)
    runs = []
    for ch in text:
        f = luxi18n.face(ord(ch), size, wght, wght >= 600, (code,))
        f = f_inter if getattr(f, "path", "") == luxi18n.FONT_INTER else f
        if runs and runs[-1][0] is f:
            runs[-1][1] += ch
        else:
            runs.append([f, ch])
    if len(runs) == 1 and runs[0][0] is f_inter:
        x0, y0, x1, y1 = f_inter.getbbox(text)
        im = Image.new("L", (x1 - x0 + 4, y1 - y0 + 4), 0)
        ImageDraw.Draw(im).text((2 - x0, 2 - y0), text, font=f_inter, fill=255)
        return im
    w = int(sum(f.getlength(s) for f, s in runs)) + 8 * size
    im = Image.new("L", (w, 3 * size), 0)
    d, x = ImageDraw.Draw(im), 4 * size
    for f, s in runs:
        d.text((x, 2 * size), s, font=f, fill=255, anchor="ls")
        x += f.getlength(s)
    x0, y0, x1, y1 = im.getbbox()
    return im.crop((x0 - 2, y0 - 2, x1 + 2, y1 + 2))


def captions():
    """The code screen's words (luxremote draws no text itself): for every language its main line
    (36 px) and its key hint (22 px), the English main line once more at 26 px (the second line
    under another language) and the address. Lines wider than the screen allows are set smaller."""
    cats = luxi18n.load(os.path.join(HERE, "lang"))
    codes = [c for c, _, _ in luxi18n.languages() if c in cats]
    def fit(text, size, wght, code, width=1000):
        while True:
            m = line_mask(text, size, wght, code)
            if m.width <= width or size <= 18:
                return m
            size -= 1
    scan = [fit(cats[c][1]["wall.scan"], 36, 600, c) for c in codes]
    back = [fit(cats[c][1]["wall.back"], 22, 420, c) for c in codes]
    return codes, scan, back, fit(cats["en"][1]["wall.scan"], 26, 420, "en"), line_mask("luxmips.local:8320", 24, 420, "en")


def rle(im):
    """8-bit coverage, row by row: a byte b < 128 is b + 1 empty pixels, b >= 128 is b - 127
    coverage bytes that follow. Returns the bytes and every row's offset."""
    a = np.asarray(im, dtype=np.uint8)
    out, rows = bytearray(), []
    for r in a:
        rows.append(len(out))
        x, w = 0, len(r)
        while x < w:
            if r[x] == 0:
                n = 1
                while x + n < w and r[x + n] == 0 and n < 128:
                    n += 1
                out.append(n - 1)
            else:
                n = 1
                while x + n < w and r[x + n] != 0 and n < 128:
                    n += 1
                out.append(127 + n)
                out += bytes(r[x:x + n])
            x += n
    return bytes(out), rows


def carray(name, data):
    lines = []
    for i in range(0, len(data), 24):
        lines.append(",".join(str(b) for b in data[i:i + 24]))
    return "static const unsigned char %s[%d] = {\n%s\n};\n" % (name, len(data), ",\n".join(lines))


def main(out):
    page = open(os.path.join(HERE, "web", "index.html"), encoding="utf-8").read()
    tables, langs = page_words()
    js = lambda v: json.dumps(v, ensure_ascii=False, separators=(",", ":")).replace("</", "<\\/")
    assert "{/*LANG*/}" in page and "[/*LANGS*/]" in page, "index.html: the word table placeholders are missing"
    page = page.replace("{/*LANG*/}", js(tables)).replace("[/*LANGS*/]", js(langs)).encode()
    manifest = json.dumps({
        "name": "LuxMIPS", "short_name": "LuxMIPS", "id": "/", "scope": "/",
        "description": "Phone remote for the LuxMIPS projector",
        "display": "standalone", "orientation": "any",
        "background_color": "#050403", "theme_color": "#050403",
        "icons": [{"src": "icon-%d.png" % n, "sizes": "%dx%d" % (n, n), "type": "image/png", "purpose": "any"} for n in SIZES] +
                 [{"src": "icon-maskable-%d.png" % n, "sizes": "%dx%d" % (n, n), "type": "image/png", "purpose": "maskable"} for n in (192, 512)] +
                 [{"src": "icon.svg", "sizes": "any", "type": "image/svg+xml"}],
    }, ensure_ascii=False, indent=1).encode()
    files = [
        ("/index.html", "text/html; charset=utf-8", page, True, "no-cache"),
        ("/manifest.webmanifest", "application/manifest+json", manifest, True, "no-cache"),
        ("/icon.svg", "image/svg+xml", SVG.encode(), True, "max-age=86400"),
        ("/apple-touch-icon.png", "image/png", png(icon(180, True)), False, "max-age=86400"),
        ("/sw.js", "text/javascript", SW.encode(), True, "no-cache"),
        # 2 s of black, 16x16, looped muted: keeps the phone's screen on where Wake Lock is not
        # allowed (plain HTTP); made with ffmpeg once (see README)
        ("/nosleep.mp4", "video/mp4", open(os.path.join(HERE, "web", "nosleep.mp4"), "rb").read(), False, "max-age=86400"),
    ] + [("/icon-%d.png" % n, "image/png", png(icon(n)), False, "max-age=86400") for n in SIZES] \
      + [("/icon-maskable-%d.png" % n, "image/png", png(icon(n, True)), False, "max-age=86400") for n in (192, 512)]
    f = font(cp for cp in luxi18n.codepoints([os.path.join(HERE, "web", "lang")]) if cp < 0x600 or 0x1E00 <= cp < 0x2000)
    if f:
        files.append(("/inter.woff2", "font/woff2", f, False, "max-age=604800"))
    src = ["/* generated by mkweb.py from web/: do not edit */", "#ifndef WEB_H", "#define WEB_H",
           "struct asset { const char *path, *type; const unsigned char *data; unsigned len;",
           "\tconst unsigned char *gz_data; unsigned gz_len; const char *cache; };"]
    table = []
    total = 0
    for i, (path, typ, data, gz, cache) in enumerate(files):
        src.append(carray("a%d" % i, data))
        total += len(data)
        if gz:
            z = gzip.compress(data, 9, mtime=0)
            src.append(carray("z%d" % i, z))
            total += len(z)
            table.append('\t{ "%s", "%s", a%d, %d, z%d, %d, "%s" },' % (path, typ, i, len(data), i, len(z), cache))
            print("mkweb: %-22s %7d bytes, gzip %6d" % (path, len(data), len(z)))
        else:
            table.append('\t{ "%s", "%s", a%d, %d, 0, 0, "%s" },' % (path, typ, i, len(data), cache))
            print("mkweb: %-22s %7d bytes" % (path, len(data)))
    codes, scan, back, en2, addr = captions()
    src.append("/* the code screen's words (luxremote.c code_row()): cap_scan[i] and cap_back[i] are in language cap_lang[i] */")
    src.append("struct cap { int w, h; const unsigned char *rle; const unsigned short *row; };")
    caps, size = [], 0
    for name, im in [("scan_%d" % i, m) for i, m in enumerate(scan)] + [("back_%d" % i, m) for i, m in enumerate(back)] + \
                    [("en2", en2), ("addr", addr)]:
        data, rows = rle(im)
        assert len(data) < 65536
        src.append(carray("c_" + name, data))
        src.append("static const unsigned short r_%s[%d] = { %s };" % (name, len(rows), ",".join(map(str, rows))))
        caps.append("{ %d, %d, c_%s, r_%s }" % (im.width, im.height, name, name))
        size += len(data) + 2 * len(rows)
    n = len(codes)
    src.append("#define CAP_NLANG %d" % n)
    src.append("static const char *const cap_lang[CAP_NLANG] = { %s };" % ", ".join('"%s"' % c for c in codes))
    src.append("static const struct cap cap_scan[CAP_NLANG] = {\n\t%s\n};" % ",\n\t".join(caps[:n]))
    src.append("static const struct cap cap_back[CAP_NLANG] = {\n\t%s\n};" % ",\n\t".join(caps[n:2 * n]))
    src.append("static const struct cap cap_en2 = %s, cap_addr = %s;" % (caps[2 * n], caps[2 * n + 1]))
    print("mkweb: code screen words, %d languages, %d bytes (run-length coded)" % (n, size))
    src.append("static const struct asset assets[] = {\n%s\n\t{ 0, 0, 0, 0, 0, 0, 0 }\n};" % "\n".join(table))
    src.append("#endif")
    open(out, "w").write("\n".join(src) + "\n")
    print("mkweb: %s, %d bytes of assets" % (out, total))


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "web.h"))
