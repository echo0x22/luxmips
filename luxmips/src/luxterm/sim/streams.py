#!/usr/bin/env python3
"""Byte streams for the host simulation: what the mockups' sessions print (busybox top, a shell,
luxfetch, ping, from the design generator's own functions), as a pty would deliver them
(ONLCR: "\\r\\n"). Written to sim/streams/*.bin."""
import os, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "../../../tools/design"))
import luxmenu_mock as M  # noqa: E402

out = os.path.join(HERE, "streams")
os.makedirs(out, exist_ok=True)
J = lambda lines: "\r\n".join(lines)
TOP = lambda c, r: "\033[?25l\033[H\033[J" + J(M.top(c, r))
streams = {
    "one": J([M.PS("luxfetch")] + M.luxfetch() + [M.PS("uptime"), " 21:47:09 up  3:12,  1 users,  load average: 0.31, 0.22, 0.14",
              M.PS("ls /usr/local/bin")] + M.ls_bin(88) + [M.PS("cat /proc/loadavg"), "0.31 0.22 0.14 1/41 1203", M.PS()]),
    "top26": TOP(50, 26),
    "top11": TOP(50, 11),
    "shell50": J(M.sess_shell(50)),
    "meminfo": J(M.sess_meminfo()),
    "fetch14": J([M.PS("luxfetch")] + M.luxfetch() + [M.PS()]),
    "ping": J(M.sess_ping(8)) + "\r\n",
}
for k, v in streams.items():
    open(os.path.join(out, k + ".bin"), "wb").write(v.encode())
print("streams:", ", ".join(sorted(streams)))
