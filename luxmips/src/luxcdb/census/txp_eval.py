#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Client image memory of a game with a texture pack active (the pack's file replaces a server image of
the same name, SourceImageCache::insert prefer_local).  usage: txp_eval.py GAME_DIR TXP_ZIP..."""
import os, struct, sys, zipfile, collections

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from analyze import img_dims, MEDIA_DIRS  # noqa: E402


def game_images(gdir):
    out = {}
    for root, dirs, files in os.walk(gdir, followlinks=True):
        rel = os.path.relpath(root, gdir).split(os.sep)
        # mods/<mod>/<mediadir>/...  or textures/...
        if not ((len(rel) >= 3 and rel[0] == "mods" and rel[2] in MEDIA_DIRS) or rel[0] == "textures"):
            continue
        for f in files:
            if f.lower().endswith((".png", ".jpg", ".tga")) and f not in out:
                with open(os.path.join(root, f), "rb") as fh:
                    d = img_dims(f, fh.read())
                if d:
                    out[f] = d
    return out


g = game_images(sys.argv[1])
base_px = sum(w * h for w, h in g.values())
print(f"game {os.path.basename(sys.argv[1])}: {len(g)} images, {base_px * 4 / 1e6:.2f} MB RGBA")
for zp in sys.argv[2:]:
    z = zipfile.ZipFile(zp)
    pack = {}
    for i in z.infolist():
        n = i.filename.rsplit("/", 1)[-1]
        if n in g and n not in pack:
            d = img_dims(n, z.read(i))
            if d:
                pack[n] = d
    px = sum((pack.get(n) or d)[0] * (pack.get(n) or d)[1] for n, d in g.items())
    sides = collections.Counter(min(d) for d in pack.values())
    typical = sides.most_common(1)[0][0] if sides else None
    print(f"{os.path.basename(zp)[:46]:46} replaces {len(pack):4}/{len(g)}  typical {typical}px  "
          f"RGBA {px * 4 / 1e6:6.2f} MB  (x{px / base_px:.1f})")
