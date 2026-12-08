#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Print the static analysis JSON(s) as a table.  usage: table_static.py JSON..."""
import json, sys

rows = []
for f in sys.argv[1:]:
    rows += json.load(open(f))
print(f'{"package":44} {"mods":>4} {"imgs":>5} {"rgbaMB":>7} {"16/32/64/128/>128":>19} {"maxpx":>5} '
      f'{"oggN":>5} {"oggSec":>7} {"mdl/anim":>9} {"luaKB":>6} {"ent":>3} {"abm":>3} {"gstep":>5} {"ongen":>5} '
      f'{"mgscr":>5} {"async":>5} {"mob":>4} {"http":>4} mapgen-conf')
for r in sorted(rows, key=lambda r: r.get("images", {}).get("rgba_mb", 0)):
    if "error" in r:
        print(r["path"], r["error"])
        continue
    i, a = r["images"], r["api"]
    h = {int(k): v for k, v in i["hist"].items()}
    hs = "/".join(str(h.get(k, 0)) for k in (16, 32, 64, 128)) + "/" + str(sum(v for k, v in h.items() if k > 128))
    mg = r["conf"].get("disallowed_mapgens", "")
    if r["conf"].get("allowed_mapgens"):
        mg += " allowed=" + r["conf"]["allowed_mapgens"]
    lm = ",".join(k for k in r.get("mapgen_settings_from_lua", {}) if k.startswith("mg_name"))
    print(f'{r["path"][:44]:44} {r["mods"]:4} {i["count"]:5} {i["rgba_mb"]:7.2f} {hs:>19} {i["max_side"]:5} '
          f'{r["sounds"]["count"]:5} {r["sounds"]["seconds"]:7.0f} {r["models"]["count"]:4}/{r["models"]["animated"]:<4} '
          f'{r["lua"]["bytes"] // 1000:6} {a.get("register_entity", 0):3} {a.get("register_abm", 0):3} '
          f'{a.get("register_globalstep", 0):5} {a.get("register_on_generated", 0):5} {a.get("register_mapgen_script", 0):5} '
          f'{a.get("register_async_dofile", 0) + a.get("handle_async", 0):5} {a.get("mob_api", 0):4} {a.get("http_api", 0):4} '
          f'{("no:" + mg) if mg else ""} {lm}')
