#!/usr/bin/env python3
"""instance-inter.py VARIABLE.ttf OUT_DIR: static Inter Regular (wght 400) and SemiBold (600) at opsz 14,
with Noto Sans Thai and Noto Sans Arabic (Regular / Bold, from the font paths luxmips/tools/luxi18n.py
uses) merged in. NetSurf's framebuffer frontend has one font file per face and no fallback, so a
script the face lacks shows as boxes; merged, Thai pages and the Arabic start page (written shaped,
tools/mkstart.py) render with the sans-serif face. Missing Noto files: a warning, plain Inter.
The head table keeps the source's timestamps, so the output is the same on every run."""
import os
import sys
import tempfile

from fontTools import merge
from fontTools.ttLib import TTFont
from fontTools.ttLib.scaleUpem import scale_upem
from fontTools.varLib import instancer

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "tools"))
import luxi18n  # noqa: E402

src, out = sys.argv[1], sys.argv[2]
for weight, name, extra in ((400, "Regular", (luxi18n.FONT_TH_REG, luxi18n.FONT_AR_REG)),
                            (600, "SemiBold", (luxi18n.FONT_TH_BLD, luxi18n.FONT_AR_BLD))):
    font = TTFont(src, recalcTimestamp=False)
    static = instancer.instantiateVariableFont(font, {"wght": weight, "opsz": 14})
    static.recalcTimestamp = False
    path = f"{out}/Inter-{name}.ttf"
    static.save(path)
    have = [p for p in extra if os.path.isfile(p)]
    if len(have) != len(extra):
        print("instance-inter.py: missing %s: Inter-%s.ttf without them" % (
            ", ".join(sorted(set(extra) - set(have))), name), file=sys.stderr)
        continue
    upem = static["head"].unitsPerEm
    with tempfile.TemporaryDirectory() as tmp:
        parts = [path]
        for p in have:
            f = TTFont(p, recalcTimestamp=False)
            scale_upem(f, upem)
            parts.append(os.path.join(tmp, os.path.basename(p)))
            f.save(parts[-1])
        merged = merge.Merger(options=merge.Options(drop_tables=["vhea", "vmtx", "STAT", "meta", "DSIG"])).merge(parts)
        merged["head"].created = static["head"].created
        merged["head"].modified = static["head"].modified
        # Inter's own vertical metrics (the merge takes the largest): Latin pages keep their line height
        for table, fields in (("hhea", ("ascent", "descent", "lineGap")),
                              ("OS/2", ("sTypoAscender", "sTypoDescender", "sTypoLineGap", "usWinAscent", "usWinDescent"))):
            for field in fields:
                setattr(merged[table], field, getattr(static[table], field))
        merged.recalcTimestamp = False
        merged.save(path)
