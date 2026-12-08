#!/usr/bin/env python3
"""Symbolise luxanti's LUXANTI_HEAPPROF=1 report (lines "HEAP <KiB> KiB <n> blocks site 0x...").
usage: heapprof.py LOG BINARY.unstripped [ADDR2LINE]"""
import re, subprocess, sys

log, binary = sys.argv[1], sys.argv[2]
a2l = sys.argv[3] if len(sys.argv) > 3 else "addr2line"
rows = [m.groups() for m in re.finditer(r"HEAP\s+(\d+) KiB\s+(\d+) blocks site 0x([0-9a-f]+)", open(log).read())]
rows = rows[-80:]		# the last report
if not rows:
    sys.exit("no HEAP lines")
out = subprocess.run([a2l, "-f", "-C", "-i", "-e", binary] + ["0x" + r[2] for r in rows],
                     capture_output=True, text=True).stdout.splitlines()
# with -i, inlined frames add extra function/file pairs: re-run per address for clarity
total = sum(int(r[0]) for r in rows)
for kib, n, addr in rows:
    o = subprocess.run([a2l, "-f", "-C", "-i", "-e", binary, "0x" + addr], capture_output=True, text=True).stdout.splitlines()
    funcs = [o[i] for i in range(0, len(o), 2)]
    loc = o[1].split("/")[-1] if len(o) > 1 else ""
    print(f"{int(kib):8d} KiB {int(n):7d}  {' <- '.join(f[:70] for f in funcs[:3])}  [{loc}]")
print(f"{total:8d} KiB in the listed sites")
