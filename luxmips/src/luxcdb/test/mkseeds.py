#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""luxcdb fuzz seeds: mkseeds.py DIR -> DIR/{json,zip,conf,png}/ with a few valid inputs each."""
import os, struct, subprocess, sys, zlib
here = os.path.dirname(os.path.abspath(__file__))
out = sys.argv[1]
for t in ("json", "zip", "conf", "png"):
    os.makedirs(os.path.join(out, t), exist_ok=True)
w = lambda t, n, d: open(os.path.join(out, t, n), "wb").write(d)
w("json", "list", b'[{"author":"Wuzzy","name":"tutorial","release":28723,"aliases":["a/b"],"title":"T\\u00e9\\ud83d\\ude00"}]')
w("json", "rec", b'{"id":1,"size":5967812,"sha256":"50fb","url":"https://cdn.content.luanti.org/uploads/x.zip","n":null,"b":true,"f":-1.5e3}')
w("conf", "world", b"world_name = W\ngameid = g\n# c\ndesc = \"\"\"\na\nb\n\"\"\"\ngrp = {\n\tx = 1\n}\n[end_of_params]\n")
def png(wd, ht):
    rows = b"".join(b"\0" + bytes(4 * wd) for _ in range(ht))
    c = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    return b"\x89PNG\r\n\x1a\n" + c(b"IHDR", struct.pack(">IIBBBBB", wd, ht, 8, 6, 0, 0, 0)) + c(b"IDAT", zlib.compress(rows)) + c(b"IEND", b"")
w("png", "rgba", png(8, 6))
zd = os.path.join(out, "zipcases")
subprocess.run([sys.executable, "-I", os.path.join(here, "mkzips.py"), zd], check=True, capture_output=True)
for n in ("ok_basic", "ok_dirs_and_stored", "symlink_skipped", "ok_data_descriptor", "crc_mismatch"):
    w("zip", n, open(os.path.join(zd, n + ".zip"), "rb").read())
