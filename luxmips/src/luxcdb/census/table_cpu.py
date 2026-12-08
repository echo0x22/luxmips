#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Per-thread CPU over the steady window of survey_sp runs.  usage: table_cpu.py JSONL..."""
import json, sys

rows = [json.loads(l) for f in sys.argv[1:] for l in open(f)]
base = next((r for r in rows if r["key"] == "luxanti/minetest_lite" and r.get("window_cpu_s")), None)
bs = (base["window_cpu_s"].get("Server", 0) / base["window_s"]) if base else None
print(f'{"key":32} {"win":>4} {"Server%":>7} {"xLite":>6} {"main%":>6} {"emerge%":>7} {"mesh%":>6} {"objs":>4} {"luaPlayMB":>9} {"rssMB":>5}')
for r in rows:
    w, t, ws = r.get("window_cpu_s") or {}, r.get("last_tick") or {}, r.get("window_s") or 0
    if not ws:
        print(f'{r["key"][:32]:32} (no window)')
        continue
    pct = lambda k: 100 * w.get(k, 0) / ws
    x = (w.get("Server", 0) / ws) / bs if bs else 0
    print(f'{r["key"][:32]:32} {ws:4.0f} {pct("Server"):7.2f} {x:6.1f} {pct("luanti"):6.2f} {pct("Emerge-0"):7.2f} '
          f'{pct("MeshUpdate"):6.2f} {t.get("active_objects", "-")!s:>4} {(t.get("lua_kb") or 0) / 1024:9.1f} {r.get("end_rss_mb")!s:>5}')
