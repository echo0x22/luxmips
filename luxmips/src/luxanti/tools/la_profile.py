#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Per-function MIPS instruction counts from la_icount's profile file, for the main thread and
for the other threads. usage: la_profile.py PROFILE NM_OUTPUT FRAMES [TOP]"""
import bisect, re, sys

prof, nmfile, frames = sys.argv[1], sys.argv[2], max(1, int(sys.argv[3]))
top = int(sys.argv[4]) if len(sys.argv) > 4 else 40
syms = []
for line in open(nmfile):
    parts = line.split()
    if len(parts) == 3 and parts[1] in 'tTwW':
        syms.append((int(parts[0], 16), parts[2]))
syms.sort()
addrs = [a for a, _ in syms]
tot = [{}, {}]
grand = [0, 0]
for line in open(prof):
    vaddr, n, e0, e1 = line.split()
    i = bisect.bisect_right(addrs, int(vaddr, 16)) - 1
    name = syms[i][1] if i >= 0 else '?'
    for k, e in enumerate((e0, e1)):
        c = int(n) * int(e)
        tot[k][name] = tot[k].get(name, 0) + c
        grand[k] += c
SOFTFP = re.compile(r"^__(add|sub|mul|div|neg|cmp|eq|ne|lt|le|gt|ge|un|unord|fix|fixuns|float|floatun|extend|trunc|pow|powi)[a-z]*[sdt]f[0-9]?$|^__(fix|float)")
for k, title in enumerate(("main thread", "other threads")):
    soft = sum(c for nme, c in tot[k].items() if SOFTFP.match(nme))
    print(f"== {title}: {grand[k] // frames} instructions per frame ({frames} frames); "
          f"soft-float library {soft // frames} ({100.0 * soft / max(1, grand[k]):.1f}%)")
    for name, c in sorted(tot[k].items(), key=lambda kv: -kv[1])[:top]:
        print(f"{c // frames:>12} {100.0 * c / max(1, grand[k]):5.1f}%  {name}")
