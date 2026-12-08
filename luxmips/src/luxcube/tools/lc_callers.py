#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Who calls the soft-float code: lc_icount's callers file (leaf= / callers= options) per caller
function and per call site, with the leaf function that was entered.
usage: lc_callers.py --leaf NM_OUTPUT > leaf.txt   (address ranges for lc_icount's leaf= option)
       lc_callers.py CALLERS NM_OUTPUT FRAMES TOTAL_PER_FRAME [TOP] [UNSTRIPPED_ELF ADDR2LINE]"""
import bisect, re, subprocess, sys

# libgcc's soft-float routines, libm and ClassiCube's float helpers: their instructions are
# charged to the code that called them
LEAF = re.compile(r'^(__(add|sub|mul|div|neg)[sd]f3|__(eq|ne|ge|gt|le|lt|unord)[sd]f2|__fix(uns)?[sd]f[sd]i'
                  r'|__float(un)?[sd]i[sd]f|__floatun?di[sd]f|__extendsfdf2|__truncdfsf2|__clzsi2'
                  r'|sqrtf?|fabsf?|scalbnf?|fmodf?|frexpf?|sinf|cosf|Math_(Floor|Ceil|Sign|Lerp|ClampAngle'
                  r'|LerpAngle|Mod1|SinF|CosF|Exp2|Log2|Atan2f))$')

if sys.argv[1] == '--leaf':
    syms = sorted({(int(p[0], 16), p[2]) for p in (l.split() for l in open(sys.argv[2]))
                   if len(p) == 3 and p[1] in 'tTwW'})
    starts = sorted({a for a, _ in syms})
    done = set()
    for a, name in syms:
        i = bisect.bisect_right(starts, a)
        if LEAF.match(name) and a not in done and i < len(starts):
            done.add(a)
            print(f"{a:x} {starts[i]:x}")
    sys.exit(0)

path, nmfile, frames, total = sys.argv[1], sys.argv[2], max(1, int(sys.argv[3])), int(sys.argv[4])
top = int(sys.argv[5]) if len(sys.argv) > 5 else 30
elf, a2l = (sys.argv[6], sys.argv[7]) if len(sys.argv) > 7 else (None, None)
syms = []
for line in open(nmfile):
    parts = line.split()
    if len(parts) == 3 and parts[1] in 'tTwW':
        syms.append((int(parts[0], 16), parts[2]))
syms.sort()
addrs = [a for a, _ in syms]

def fn(a):
    i = bisect.bisect_right(addrs, a) - 1
    return syms[i][1] if i >= 0 else '?'

byfn, byleaf, bysite, grand = {}, {}, {}, 0
for line in open(path):
    caller, entry, n = line.split()
    caller, entry, n = int(caller, 16), int(entry, 16), int(n)
    f, l = fn(caller), fn(entry)
    byfn[f] = byfn.get(f, 0) + n
    byleaf[l] = byleaf.get(l, 0) + n
    bysite[(caller, f)] = bysite.get((caller, f), 0) + n
    grand += n
pf = lambda c: f"{c // frames:>10} {100.0 * c / frames / total:5.2f}%"
print(f"{grand // frames} soft-float/maths instructions per frame = {100.0 * grand / frames / total:.2f}% of {total}")
print("-- by leaf function entered")
for k, c in sorted(byleaf.items(), key=lambda kv: -kv[1])[:top]:
    print(pf(c), k)
print("-- by calling function")
for k, c in sorted(byfn.items(), key=lambda kv: -kv[1])[:top]:
    print(pf(c), k)
print("-- by call site (the block that made the call)")
sites = sorted(bysite.items(), key=lambda kv: -kv[1])[:top]
lines = {}
if elf:
    out = subprocess.run([a2l, '-e', elf] + [hex(a) for (a, _), _ in sites], capture_output=True, text=True).stdout.split()
    lines = {a: out[i] for i, ((a, _), _) in enumerate(sites) if i < len(out)}
for (a, f), c in sites:
    print(pf(c), hex(a), f, lines.get(a, '').rsplit('/', 1)[-1])
