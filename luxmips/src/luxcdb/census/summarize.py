#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Summarize fetched ContentDB package JSONs: one line per package.
usage: summarize.py DIR [--json OUT]"""
import json, os, sys

d = sys.argv[1]
rows = []
for fn in sorted(os.listdir(d)):
    j = json.load(open(os.path.join(d, fn)))
    p, rels = j["pkg"], j["releases"]
    rel = rels[0] if rels else {}
    mn = (rel.get("min_minetest_version") or {}).get("name")
    mx = (rel.get("max_minetest_version") or {}).get("name")
    tags = p.get("tags", [])
    cats = [t[9:] for t in tags if t.startswith("category_")]
    feats = [t for t in tags if not t.startswith("category_")]
    rows.append({
        "key": p["author"] + "/" + p["name"], "title": p["title"], "type": p["type"],
        "dev_state": p.get("dev_state"), "cats": cats, "feats": feats,
        "warnings": p.get("content_warnings", []), "mods": len(p.get("provides", [])),
        "release": rel.get("id"), "rel_date": (rel.get("release_date") or "")[:10],
        "size_mb": round(rel.get("size", 0) / 1e6, 2), "min": mn, "max": mx,
        "downloads": p.get("downloads"), "score": p.get("score"), "license": p.get("license"),
        "media_license": p.get("media_license"), "n_releases": len(rels),
    })
if "--json" in sys.argv:
    json.dump(rows, open(sys.argv[sys.argv.index("--json") + 1], "w"), indent=1)
for r in sorted(rows, key=lambda r: -(r["score"] or 0)):
    print(f'{r["key"]:38} {r["size_mb"]:7.2f}MB mods={r["mods"]:3} {r["dev_state"] or "-":18} '
          f'min={r["min"]} max={r["max"]} rel={r["rel_date"]} cats={",".join(r["cats"])} '
          f'feats={",".join(r["feats"])} warn={",".join(r["warnings"])}')
