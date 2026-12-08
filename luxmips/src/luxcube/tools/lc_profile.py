#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Per-function MIPS instruction counts from lc_icount's or lc_fcount's profile file (lc_fcount's
has a fourth column, modelled D-cache misses, which is then shown too).
usage: lc_profile.py PROFILE NM_OUTPUT FRAMES [TOP]   (NM_OUTPUT = `nm -n luxcube.unstripped`)"""
import bisect, sys

prof, nmfile, frames = sys.argv[1], sys.argv[2], max(1, int(sys.argv[3]))
top = int(sys.argv[4]) if len(sys.argv) > 4 else 40
syms = []
for line in open(nmfile):
    parts = line.split()
    if len(parts) == 3 and parts[1] in 'tTwW':
        syms.append((int(parts[0], 16), parts[2]))
syms.sort()
addrs = [a for a, _ in syms]
totals, misses = {}, {}
grand = gmiss = 0
for line in open(prof):
    f = line.split()
    vaddr, n, execs = f[:3]
    i = bisect.bisect_right(addrs, int(vaddr, 16)) - 1
    name = syms[i][1] if i >= 0 else '?'
    c = int(n) * int(execs)
    totals[name] = totals.get(name, 0) + c
    grand += c
    if len(f) > 3:
        misses[name] = misses.get(name, 0) + int(f[3])
        gmiss += int(f[3])
if misses:
    print(f"{grand // frames:>12} instructions, {gmiss // frames} D-cache misses (model) per frame in total ({frames} frames)")
else:
    print(f"{grand // frames:>12} instructions per frame in total ({frames} frames)")
for name, c in sorted(totals.items(), key=lambda kv: -kv[1])[:top]:
    m = f" {misses.get(name, 0) // frames:>8} {100.0 * misses.get(name, 0) / max(gmiss, 1):5.1f}%" if misses else ""
    print(f"{c // frames:>12} {100.0 * c / grand:5.1f}%{m}  {name}")
