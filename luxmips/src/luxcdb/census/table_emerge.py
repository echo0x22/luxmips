# SPDX-License-Identifier: GPL-2.0-only
"""Map generation times of survey runs, one line per game: first and second emerge (ms), the map
generator, on_generated callbacks and the server's peak RSS.  usage: table_emerge.py JSONL"""
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
for r in rows:
    if r.get("emerge1") and r.get("emerge2"):
        L = r["loaded"]
        print("%-34s e1 %6d e2 %6d  sum %6d  mg %-10s ongen %s  srvPeakRSS %s" % (r["key"], r["emerge1"]["ms"], r["emerge2"]["ms"],
              r["emerge1"]["ms"] + r["emerge2"]["ms"], L["mg_name"], L["on_generated"], r.get("peak_rss_mb")))
