#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Names the call sites of the ALLOC lines that luxspd-host-gcstress prints with LUXSPD_ALLOCPROF=1.
usage: ls_allocprof.py RUN_LOG [CALLSITES_JSON]   (default java/lux/build/generated/c/callsites.json)"""
import json, os, re, sys

log = sys.argv[1]
cs = sys.argv[2] if len(sys.argv) > 2 else os.path.join(os.path.dirname(__file__), '../java/lux/build/generated/c/callsites.json')
sites = {c['id']: c['locations'] for c in json.load(open(cs))}
section = None
for line in open(log, errors='replace'):
    m = re.search(r'ALLOC (\S+) site (\d+): (\d+) bytes, (\d+) objects in (\d+) frames', line)
    if not m:
        continue
    name, sid, nbytes, count, frames = m.group(1), int(m.group(2)), int(m.group(3)), int(m.group(4)), int(m.group(5))
    if name != section:
        section = name
        print(f"== {name}: bytes per frame, objects per frame, where")
    loc = sites.get(sid) or [{}]
    where = ' <- '.join(f"{l.get('class', '?').split('.')[-1]}.{l.get('method', '?')}:{l.get('line', '?')}" for l in loc[:3])
    print(f"{nbytes / frames:9.0f} {count / frames:7.2f}  {where}")
