#!/usr/bin/env python3
"""Join wfd_source.py --log (pts, send time of each video PES start) with luxmiracast --log-frames
("F flip_realtime_us pts type first->complete complete->decoded decoded->flip bytes").
The clocks of laptop and projector are not synchronised: the offset is taken from the fastest
frame (first packet sent -> first packet received >= one-way delay, assumed RTT/2).
usage: latency.py SOURCE_LOG SINK_LOG [RTT_MS]"""
import sys

src = {}
for line in open(sys.argv[1]):
    p, t = map(int, line.split())
    src.setdefault(p, t)
rows = []
for line in open(sys.argv[2]):
    if not line.startswith("F "):
        continue
    f = line.split()
    flip, pts = int(f[1]), int(f[2])
    a, b, c = int(f[4]), int(f[5]), int(f[6])
    if pts in src:
        rows.append((src[pts], flip - a - b - c, a, b, c, flip))
if not rows:
    sys.exit("no matching frames")
rtt = float(sys.argv[3]) if len(sys.argv) > 3 else 5.0
off = min(r[1] - r[0] for r in rows) - rtt * 500        # us
lat = sorted((r[5] - r[0] - off) / 1000 for r in rows)
net = sorted((r[1] - r[0] - off) / 1000 for r in rows)
q = lambda v, x: v[min(len(v) - 1, int(x * len(v)))]
print("frames matched: %d of %d sent" % (len(rows), len(src)))
for name, v in (("first packet sent -> first packet received (ms)", net),
                ("first packet received -> frame complete (ms)", sorted(r[2] / 1000 for r in rows)),
                ("frame complete -> decoded (ms)", sorted(r[3] / 1000 for r in rows)),
                ("decoded -> plane flipped (ms)", sorted(r[4] / 1000 for r in rows)),
                ("first packet sent -> plane flipped (ms)", lat)):
    print("%-50s p10 %6.1f  median %6.1f  p90 %6.1f  max %6.1f" % (name, q(v, .1), q(v, .5), q(v, .9), v[-1]))
span = (rows[-1][5] - rows[0][5]) / 1e6
print("shown %.1f fps over %.1f s; +0..16.7 ms until the panel's next vsync" % ((len(rows) - 1) / span if span else 0, span))
