#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Study C (2026-11-23) -> census-2026-11-23.json: one record per surveyed game, as the catalogue
generator reads it. Run once from the study's working files; the JSON is what the repository keeps.
usage: build_census.py MERGED_JSON GAMES_SUMMARY_JSON ZIP_DIR OUT_JSON
  MERGED_JSON         merge.py's output (x86 singleplayer survey + static analysis per game)
  GAMES_SUMMARY_JSON  ContentDB metadata of the games (release ids, warnings, licences)
  ZIP_DIR             the surveyed releases as A__N__R.zip (sizes and unpacked totals)"""
import json, os, sys, zipfile

merged, summary, zdir, out = sys.argv[1:5]
meta = {g["key"]: g for g in json.load(open(summary))}
zips = {}
for f in os.listdir(zdir):
    if f.endswith(".zip") and f.count("__") == 2:
        a, n, r = f[:-4].split("__")
        zips[a + "/" + n] = (int(r), os.path.join(zdir, f))
keep = ("key title mapgen allowed disallowed extra_mb extra256_mb extra64_mb server_cpu_s lua_src_kb tex_mb "
        "tex256_mb ogg_s error loaded items mods mapgen_env async http dev_state x86_rss_mb lua_play_mb").split()
rows = []
for e in json.load(open(merged)):
    k = e["key"]
    if k.startswith("luxanti/"):          # the calibration rows (Minetest Game, lite)
        continue
    r = {x: e.get(x) for x in keep}
    m = meta.get(k, {})
    r["warnings"] = m.get("warnings", [])
    r["license"] = m.get("license")
    if k in zips:
        rel, path = zips[k]
        r["release"] = rel
        r["zip_mb"] = round(os.path.getsize(path) / 1e6, 1)
        with zipfile.ZipFile(path) as z:
            r["unpacked_mb"] = round(sum(i.file_size for i in z.infolist()) / 1e6, 1)
    else:
        r["release"] = m.get("release")
    rows.append(r)
rows.sort(key=lambda r: r["key"].lower())
json.dump({"study": "C", "date": "2026-11-23", "engine": "Luanti 5.18.0",
           "baseline": "luxanti Minetest Game (lite); deltas in MB of the x86 singleplayer survey",
           "games": rows}, open(out, "w"), indent=1, ensure_ascii=False)
print(len(rows), "games")
