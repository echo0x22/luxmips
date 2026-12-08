#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Download the release a Luanti 5.18 client would install, for each key in KEYS_FILE.
usage: download.py KEYS_FILE CLIENT_LIST_JSON OUT_DIR
CLIENT_LIST_JSON = /api/packages/?...&engine_version=5.18.0 result (gives the compatible release id)."""
import json, os, sys, time, urllib.request, urllib.parse, hashlib

UA = {"User-Agent": "luanti-content-survey/0.1"}
keys = [l.strip() for l in open(sys.argv[1]) if l.strip() and not l.startswith("#")]
rel = {p["author"] + "/" + p["name"]: p["release"] for p in json.load(open(sys.argv[2]))}
out = sys.argv[3]
os.makedirs(out, exist_ok=True)
for k in keys:
    if k not in rel:
        print("SKIP (not offered to 5.18)", k, file=sys.stderr)
        continue
    a, n = k.split("/", 1)
    fn = os.path.join(out, "%s__%s__%d.zip" % (a.replace(" ", "_"), n, rel[k]))
    if os.path.exists(fn):
        continue
    url = "https://content.luanti.org/packages/%s/%s/releases/%d/download/" % (
        urllib.parse.quote(a), urllib.parse.quote(n), rel[k])
    t = time.time()
    try:
        req = urllib.request.Request(url, headers=UA)
        with urllib.request.urlopen(req, timeout=300) as r, open(fn + ".part", "wb") as f:
            while True:
                b = r.read(1 << 20)
                if not b:
                    break
                f.write(b)
        os.rename(fn + ".part", fn)
    except Exception as e:
        print("FAIL", k, e, file=sys.stderr)
        continue
    print("ok %-36s %8.2f MB %5.1f s" % (k, os.path.getsize(fn) / 1e6, time.time() - t), file=sys.stderr)
    time.sleep(0.5)
