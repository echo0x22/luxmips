#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""mkstart.py LANG_DIR TEMPLATE OUT_DIR: the start page in every language LuxMenu offers.

Fills res/start.tmpl.html ($name fields) from lang/<code>.lang and writes OUT_DIR/start.<code>.html
for each catalog, plus OUT_DIR/start.html (English, the Choices default). res/luxsurf.sh picks the
page of the menu's language. NetSurf has no bidi or Arabic shaping and draws code points left to
right, so Arabic texts are written already shaped and in visual order (luxi18n.visual, the same
algorithm as luxi18n.h) and the right-to-left page is mirrored with CSS (right-aligned text, the
button left of the field, the hint items from right to left)."""
import html
import os
import string
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "tools"))
import luxi18n  # noqa: E402

# The toolbar's labels are still NetSurf's English ones (gui.c in patches/netsurf-0001-luxsurf.patch):
# the page names the button as it is shown. Set to True once gui.c takes toolbar.* from the catalog.
TOOLBAR_TRANSLATED = False

RTL_CSS = """/* right to left: the texts are already in visual order (tools/mkstart.py) */
.brand, .basic, .find p, .sites p, .hint { text-align: right; }
.brand span { padding-left: 0; padding-right: 14px; }
input.go { margin: 0 12px 0 0; }
"""


def main(lang_dir, template, out_dir):
    cats = luxi18n.load(lang_dir)
    en = cats["en"][1]
    with open(template, encoding="utf-8") as f:
        tpl = string.Template(f.read())
    os.makedirs(out_dir, exist_ok=True)
    for code, (meta, s) in sorted(cats.items()):
        rtl = meta.get("rtl", "0") == "1"
        tr = (lambda t: luxi18n.visual(t)) if rtl else (lambda t: t)
        t = lambda k: html.escape(tr(s.get(k) or en[k]), quote=False)  # noqa: E731
        block = (s if TOOLBAR_TRANSLATED else en)["toolbar.block"]
        sub = html.escape(tr((s.get("page.adblock") or en["page.adblock"]).replace("%s", block)), quote=False)
        go = html.escape(tr(s.get("page.search_go") or en["page.search_go"]), quote=True)
        field = '<input class="q" type="text" name="q" value="">'
        button = '<input class="go" type="submit" value="%s">' % go
        hint = [("hint.arrows_key", "hint.arrows"), ("OK", "hint.ok"), ("BACK", "hint.back"), ("PLAY", "hint.play")]
        items = []
        for key, does in hint:
            kname = t(key) if key.startswith("hint.") else key
            items.append("%s <b>%s</b>" % (t(does), kname) if rtl else "<b>%s</b> %s" % (kname, t(does)))
        host = s.get("page.wikipedia") or en["page.wikipedia"]
        wiki_url = "https://%s.m.%s/" % (host.split(".", 1)[0], host.split(".", 1)[1])
        if code in ("zh-CN", "zh-TW"):
            wiki_url += code.lower() + "/"
        page = tpl.substitute(
            lang=code, title=t("page.title"), rtl_css=RTL_CSS if rtl else "",
            brand=('<div class="brand"><span>%s</span>LuxSurf</div>' if rtl else
                   '<div class="brand">LuxSurf<span>%s</span></div>') % sub,
            basic=t("page.basic"), search=t("page.search"), bar='<div class="bar">%s</div>' % (button + field if rtl else field + button),
            sites=t("page.sites"), wiki_url=wiki_url, wiki_host=html.escape(host),
            hint=" · ".join(reversed(items) if rtl else items))
        with open(os.path.join(out_dir, "start.%s.html" % code), "w", encoding="utf-8") as f:
            f.write(page)
        if code == "en":
            with open(os.path.join(out_dir, "start.html"), "w", encoding="utf-8") as f:
                f.write(page)
    print("start pages:", len(cats), "languages")


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    main(*sys.argv[1:])
