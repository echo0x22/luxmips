#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Fetch ContentDB package details + release lists for a list of author/name keys.
usage: fetch.py KEYS_FILE OUT_DIR   (polite: one request at a time, 0.3 s apart)"""
import json, os, sys, time, urllib.request, urllib.parse

API = "https://content.luanti.org/api/packages/"
UA = {"User-Agent": "luanti-content-survey/0.1"}

def get(url):
    req = urllib.request.Request(url, headers=UA)
    with urllib.request.urlopen(req, timeout=60) as r:
        return json.load(r)

keys = [l.strip() for l in open(sys.argv[1]) if l.strip() and not l.startswith("#")]
out = sys.argv[2]
os.makedirs(out, exist_ok=True)
for k in keys:
    a, n = k.split("/", 1)
    base = API + urllib.parse.quote(a) + "/" + urllib.parse.quote(n) + "/"
    fn = os.path.join(out, a.replace(" ", "_") + "__" + n + ".json")
    if os.path.exists(fn):
        continue
    try:
        pkg = get(base)
        time.sleep(0.3)
        rels = get(base + "releases/")
        time.sleep(0.3)
    except Exception as e:
        print("FAIL", k, e, file=sys.stderr)
        continue
    json.dump({"pkg": pkg, "releases": rels}, open(fn, "w"))
    print("ok", k, len(rels), file=sys.stderr)
